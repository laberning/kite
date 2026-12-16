/// @file control.cpp
/// @brief The control channel (see the header).
/// @ingroup kite_sim

#include "sim/control.h"

#include "core/profile_802154.h"
#include "hal/radio_hal.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <map>
#include <sstream>

namespace kite::sim {

namespace {

/// The longest PSDU an `air` request may carry without its FCS.
constexpr size_t MAX_AIR_PSDU = core::ieee802154::MAX_PAYLOAD_BYTES;
/// The longest `gfsk_raw` payload an `air` request may carry: what a frame of any radio holds.
constexpr size_t MAX_AIR_GFSK_PAYLOAD = 255;
/// The longest preamble an `air` request may carry, in bytes: what `preamble_bytes` of a `tx` allows.
constexpr int64_t MAX_AIR_PREAMBLE_BYTES = 65535;

/// One value of the flat JSON object of an `air` request: a string or an integer.
struct JsonValue {
  bool is_string{false};  ///< A string (@ref text) rather than an integer (@ref number).
  std::string text;       ///< The string, without quotes; no escapes are supported.
  int64_t number{0};      ///< The integer.
};

/// Parses a flat JSON object `{"k":v,...}` whose values are integers or strings without escapes.
/// @return false with @p error for anything else, including a repeated key.
bool parse_flat_json(const std::string &text, std::map<std::string, JsonValue> &out, std::string &error) {
  size_t i = 0;
  auto skip = [&] {
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])) != 0)
      i++;
  };
  auto quoted = [&](std::string &into) {
    if (i >= text.size() || text[i] != '"')
      return false;
    const size_t end = text.find('"', i + 1);
    if (end == std::string::npos)
      return false;
    into = text.substr(i + 1, end - i - 1);
    i = end + 1;
    return into.find('\\') == std::string::npos;
  };
  skip();
  if (i >= text.size() || text[i++] != '{') {
    error = "the frame is not a JSON object";
    return false;
  }
  skip();
  if (i < text.size() && text[i] == '}') {
    i++;
  } else {
    while (true) {
      skip();
      std::string key;
      if (!quoted(key)) {
        error = "a key is not a plain string";
        return false;
      }
      skip();
      if (i >= text.size() || text[i++] != ':') {
        error = "a colon is missing after \"" + key + "\"";
        return false;
      }
      skip();
      JsonValue value;
      if (i < text.size() && text[i] == '"') {
        value.is_string = true;
        if (!quoted(value.text)) {
          error = "the string of \"" + key + "\" is not plain";
          return false;
        }
      } else {
        const char *begin = text.c_str() + i;
        char *end = nullptr;
        errno = 0;
        value.number = std::strtoll(begin, &end, 10);
        if (end == begin || errno != 0) {
          error = "the value of \"" + key + "\" is not an integer or a string";
          return false;
        }
        i += static_cast<size_t>(end - begin);
      }
      if (!out.emplace(key, value).second) {
        error = "\"" + key + "\" appears twice";
        return false;
      }
      skip();
      if (i < text.size() && text[i] == ',') {
        i++;
        continue;
      }
      if (i < text.size() && text[i] == '}') {
        i++;
        break;
      }
      error = "the object is not closed";
      return false;
    }
  }
  skip();
  if (i != text.size()) {
    error = "text follows the object";
    return false;
  }
  return true;
}

/// @p hex as bytes; false for an odd length or a character that is not a hex digit.
bool from_hex(const std::string &hex, std::vector<uint8_t> &out) {
  if (hex.size() % 2 != 0)
    return false;
  out.clear();
  for (size_t i = 0; i < hex.size(); i += 2) {
    const std::string pair = hex.substr(i, 2);
    if (std::isxdigit(static_cast<unsigned char>(pair[0])) == 0 ||
        std::isxdigit(static_cast<unsigned char>(pair[1])) == 0)
      return false;
    out.push_back(static_cast<uint8_t>(std::strtoul(pair.c_str(), nullptr, 16)));
  }
  return true;
}

/// @p bytes as lower-case hex.
std::string to_hex(const uint8_t *bytes, size_t len) {
  static const char DIGITS[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < len; i++) {
    out.push_back(DIGITS[bytes[i] >> 4]);
    out.push_back(DIGITS[bytes[i] & 0x0FU]);
  }
  return out;
}

/// An unsigned integer from @p text, false unless the whole text is one.
bool parse_uint(const std::string &text, uint64_t &out) {
  if (text.empty() || std::isdigit(static_cast<unsigned char>(text[0])) == 0)
    return false;
  char *end = nullptr;
  errno = 0;
  out = std::strtoull(text.c_str(), &end, 10);
  return *end == '\0' && errno == 0;
}

/// The words of @p line, split at whitespace.
std::vector<std::string> words(const std::string &line) {
  std::istringstream in(line);
  std::vector<std::string> out;
  for (std::string word; in >> word;)
    out.push_back(word);
  return out;
}

/// Parses the JSON of an `air` request into @p frame.
bool parse_air(const std::string &json, SimAir::Frame &frame, std::string &error) {
  std::map<std::string, JsonValue> object;
  if (!parse_flat_json(json, object, error))
    return false;
  static const char *const KNOWN[] = {"freq_hz",   "t_us",           "psdu_hex",    "fcs",      "sfd",
                                      "level_dbm", "preamble_bytes", "bitrate_bps", "sync_hex", "payload_hex"};
  for (const auto &entry : object) {
    bool known = false;
    for (const char *name : KNOWN)
      known = known || entry.first == name;
    if (!known) {
      error = "unknown key \"" + entry.first + "\"";
      return false;
    }
  }
  auto number = [&](const char *key, int64_t low, int64_t high, int64_t fallback, bool required, int64_t &out) {
    const auto it = object.find(key);
    if (it == object.end()) {
      out = fallback;
      if (required)
        error = std::string("\"") + key + "\" is missing";
      return !required;
    }
    if (it->second.is_string || it->second.number < low || it->second.number > high) {
      error =
          std::string("\"") + key + "\" is not an integer from " + std::to_string(low) + " to " + std::to_string(high);
      return false;
    }
    out = it->second.number;
    return true;
  };
  // An optional hex string of at most @p most bytes; absent is empty.
  auto optional_hex = [&](const char *key, size_t most, std::vector<uint8_t> &out) {
    const auto it = object.find(key);
    if (it == object.end()) {
      out.clear();
      return true;
    }
    if (!it->second.is_string || !from_hex(it->second.text, out) || out.empty() || out.size() > most) {
      error = std::string("\"") + key + "\" is not hex of 1 to " + std::to_string(most) + " bytes";
      return false;
    }
    return true;
  };
  int64_t freq = 0;
  int64_t start = 0;
  int64_t sfd = 0;
  int64_t level = 0;
  if (!number("freq_hz", 1, 0xFFFFFFFFLL, 0, true, freq) || !number("t_us", 0, INT64_MAX, 0, true, start) ||
      !number("sfd", 0, 255, SimAir::IO_SFD, false, sfd) || !number("level_dbm", -128, 127, -60, false, level))
    return false;
  if (object.find("psdu_hex") == object.end() && object.find("preamble_bytes") == object.end()) {
    error = "a frame needs \"psdu_hex\" (802.15.4) or \"preamble_bytes\" and \"bitrate_bps\" (gfsk_raw)";
    return false;
  }
  if (object.find("psdu_hex") == object.end()) {
    int64_t preamble = 0;
    int64_t bitrate = 0;
    std::vector<uint8_t> sync;
    std::vector<uint8_t> payload;
    if (!number("preamble_bytes", 1, MAX_AIR_PREAMBLE_BYTES, 0, true, preamble) ||
        !number("bitrate_bps", 1, 0xFFFFFFFFLL, 0, true, bitrate) ||
        !optional_hex("sync_hex", hal::GfskConfig::SYNC_WORD_MAX, sync) ||
        !optional_hex("payload_hex", MAX_AIR_GFSK_PAYLOAD, payload))
      return false;
    for (const char *key : {"fcs", "sfd"}) {
      if (object.find(key) != object.end()) {
        error = std::string("\"") + key + "\" belongs to an 802.15.4 frame, which has \"psdu_hex\"";
        return false;
      }
    }
    frame =
        SimAir::gfsk_frame(static_cast<uint32_t>(freq), static_cast<uint64_t>(start), static_cast<uint32_t>(bitrate),
                           static_cast<uint16_t>(preamble), sync, payload, static_cast<int8_t>(level));
    return true;
  }
  for (const char *key : {"preamble_bytes", "bitrate_bps", "sync_hex", "payload_hex"}) {
    if (object.find(key) != object.end()) {
      error = std::string("\"") + key + "\" belongs to a gfsk_raw frame, which has no \"psdu_hex\"";
      return false;
    }
  }
  const auto psdu_it = object.find("psdu_hex");
  std::vector<uint8_t> psdu;
  if (!psdu_it->second.is_string || !from_hex(psdu_it->second.text, psdu) || psdu.empty() ||
      psdu.size() > MAX_AIR_PSDU) {
    error = "\"psdu_hex\" is not hex, or not 1 to " + std::to_string(MAX_AIR_PSDU) + " bytes";
    return false;
  }
  bool bad = false;
  const auto fcs_it = object.find("fcs");
  if (fcs_it != object.end()) {
    if (!fcs_it->second.is_string || (fcs_it->second.text != "good" && fcs_it->second.text != "bad")) {
      error = "\"fcs\" is not \"good\" or \"bad\"";
      return false;
    }
    bad = fcs_it->second.text == "bad";
  }
  frame = SimAir::peer_frame(static_cast<uint32_t>(freq), static_cast<uint64_t>(start), psdu, bad,
                             static_cast<uint8_t>(sfd), static_cast<int8_t>(level));
  return true;
}

}  // namespace

bool parse_request(const std::string &line, Request &out, std::string &error) {
  const std::vector<std::string> w = words(line);
  if (w.empty()) {
    error = "empty request";
    return false;
  }
  out = Request{};
  const std::string &verb = w[0];
  auto arity = [&](size_t least, size_t most) {
    if (w.size() >= least && w.size() <= most)
      return true;
    error = "\"" + verb + "\" takes " + std::to_string(least - 1) +
            (most > least ? " to " + std::to_string(most - 1) : "") + " argument(s)";
    return false;
  };
  if (verb == "now" || verb == "reset" || verb == "air_log") {
    if (!arity(1, 1))
      return false;
    out.kind = verb == "now" ? Request::Kind::NOW : verb == "reset" ? Request::Kind::RESET : Request::Kind::AIR_LOG;
    return true;
  }
  if (verb == "advance") {
    if (!arity(2, 3))
      return false;
    out.kind = Request::Kind::ADVANCE;
    if (!parse_uint(w[1], out.us) || out.us == 0) {
      error = "\"advance\" needs a whole number of us, at least 1";
      return false;
    }
    if (w.size() == 3 && w[2] != "stop") {
      error = "\"advance\" takes only the word \"stop\" after the time";
      return false;
    }
    out.stop = w.size() == 3;
    return true;
  }
  if (verb == "hold") {
    if (!arity(3, 4))
      return false;
    out.kind = Request::Kind::HOLD;
    uint64_t link = 0;
    if (!parse_uint(w[1], link) || link >= SimDevice::LINKS) {
      error = "\"hold\" needs link 0 or 1";
      return false;
    }
    out.link = static_cast<size_t>(link);
    if (w[2] != "on" && w[2] != "off") {
      error = "\"hold\" needs \"on\" or \"off\" after the link";
      return false;
    }
    out.on = w[2] == "on";
    uint64_t bytes = 0;
    if (w.size() == 4) {
      if (!out.on || !parse_uint(w[3], bytes)) {
        error = "only \"hold LINK on\" takes a buffer size, a whole number of bytes";
        return false;
      }
      out.capacity = static_cast<size_t>(bytes);
    }
    return true;
  }
  if (verb == "link_close" || verb == "link_open") {
    if (!arity(2, 2))
      return false;
    out.kind = verb == "link_close" ? Request::Kind::LINK_CLOSE : Request::Kind::LINK_OPEN;
    uint64_t link = 0;
    if (!parse_uint(w[1], link) || link >= SimDevice::LINKS) {
      error = "\"" + verb + "\" needs link 0 or 1";
      return false;
    }
    if (link == 0) {
      error = "link 0 is UART-like and has no DTR";
      return false;
    }
    out.link = static_cast<size_t>(link);
    return true;
  }
  if (verb == "air") {
    const size_t at = line.find("air");
    const std::string json = line.substr(at + 3);
    out.kind = Request::Kind::AIR;
    return parse_air(json, out.frame, error);
  }
  error = "unknown request \"" + verb + "\"";
  return false;
}

void Control::host_bytes(size_t link, const uint8_t *data, size_t len) {
  device_.link(link).inject(std::vector<uint8_t>(data, data + len));
  codec::Deframer &deframer = host_deframers_[link];
  for (size_t i = 0; i < len; i++) {
    // Only the first link is traced: each link has its own message counter, so a trace of both
    // would not be one conversation.
    if (deframer.feed(data[i]) != codec::Deframer::Result::MESSAGE || trace_ == nullptr || link != 0)
      continue;
    trace_->message('>', device_.clock().now_us(), deframer.decoded(), deframer.decoded_len());
  }
}

void Control::collect_frames_(std::vector<std::string> &out) {
  for (size_t link = 0; link < SimDevice::LINKS; link++) {
    for (const SimLink::Chunk &chunk : device_.link(link).take_output()) {
      for (uint8_t byte : chunk.bytes) {
        codec::Deframer &deframer = device_deframers_[link];
        device_leads_[link].feed(byte);
        if (deframer.feed(byte) != codec::Deframer::Result::MESSAGE)
          continue;
        out.push_back("frame " + std::to_string(link) + " " + std::to_string(chunk.t_us) + " " +
                      to_hex(deframer.decoded(), deframer.decoded_len()) + " " +
                      std::to_string(device_leads_[link].lead()));
        if (trace_ != nullptr && link == 0)
          trace_->message('<', chunk.t_us, deframer.decoded(), deframer.decoded_len());
      }
    }
  }
}

std::string Control::execute_(const Request &request, std::vector<std::string> &out) {
  SimClock &clock = device_.clock();
  switch (request.kind) {
    case Request::Kind::NOW:
      out.push_back("now " + std::to_string(clock.now_us()));
      break;
    case Request::Kind::ADVANCE:
      device_.stop_on_output(request.stop);
      clock.advance_to(clock.now_us() + request.us);
      device_.stop_on_output(false);
      out.push_back("now " + std::to_string(clock.now_us()));
      break;
    case Request::Kind::RESET:
      device_.reset_pin();
      break;
    case Request::Kind::HOLD:
      if (request.on)
        device_.link(request.link).set_capacity(request.capacity);
      device_.link(request.link).set_hold(request.on);
      device_.poll();  // a released link takes the events that waited
      break;
    case Request::Kind::LINK_CLOSE:
    case Request::Kind::LINK_OPEN:
      if (request.kind == Request::Kind::LINK_CLOSE)
        device_.link(request.link).close_port();
      else
        device_.link(request.link).open_port();
      device_.poll();  // the core notices the close or open at the current time
      break;
    case Request::Kind::AIR:
      if (request.frame.start_us < clock.now_us())
        return "the frame starts at " + std::to_string(request.frame.start_us) + " us, before now (" +
               std::to_string(clock.now_us()) + " us)";
      device_.air().add_frame(request.frame);
      break;
    case Request::Kind::AIR_LOG:
      for (const SimAir::Frame &f : device_.air().device_frames()) {
        const std::string times = std::to_string(f.freq_hz) + " " + std::to_string(f.start_us) + " " +
                                  std::to_string(f.sync_us) + " " + std::to_string(f.end_us);
        if (f.profile == SimAir::Profile::IEEE802154) {
          out.push_back("tx " + times + " " + std::to_string(f.sfd) + " " + to_hex(f.psdu.data(), f.psdu.size()));
        } else {
          out.push_back("txg " + times + " " + std::to_string(f.bitrate_bps) + " " + std::to_string(f.preamble_bytes) +
                        " " + (f.sync.empty() ? "-" : to_hex(f.sync.data(), f.sync.size())) + " " +
                        (f.psdu.empty() ? "-" : to_hex(f.psdu.data(), f.psdu.size())));
        }
      }
      break;
  }
  return "";
}

std::vector<std::string> Control::handle(const std::string &line) {
  Request request;
  std::string error;
  if (!parse_request(line, request, error))
    return {"error " + error};
  device_.poll();  // take in what the host wrote before this request, at the current time
  std::vector<std::string> data;
  error = execute_(request, data);
  if (!error.empty())
    return {"error " + error};
  std::vector<std::string> reply;
  collect_frames_(reply);  // whatever the request (or the poll before it) made the device write
  reply.insert(reply.end(), data.begin(), data.end());
  reply.push_back("ok");
  return reply;
}

}  // namespace kite::sim
