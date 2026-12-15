/// @file fuzz_dispatcher.cpp
/// @brief libFuzzer target for the whole core on the simulator: random, partly invalid commands on both
/// links, air traffic, held links, resets and the passing of time.
///
/// The input is a script of records `op len payload...` (see Script::run): bytes for a link, a well-formed
/// command the harness frames with a valid CRC, an interval of simulated time, a frame on the air (802.15.4,
/// or `gfsk_raw` when bit 5 of its first byte is set), a hold, a reset. Commands may name either radio: the
/// device is dual-band. Oracles, checked on everything the device writes:
///  - nothing crashes, reads out of bounds or trips an `assert` (ASan, UBSan, the core's own asserts);
///  - every message decodes with the codec, as a message the co-processor may send;
///  - the message counter of each link is continuous, and restarts at 0 with a boot `ready`;
///  - after the script, with the host reading again and time run on, every command that needs a reply
///    got exactly one (spec §3.1), unless a reset came after it or it was sent to the bootloader or the
///    loader (spec §3.3).
/// Seeded from the spec vectors by `scripts/fuzz_seeds.py`.
/// @ingroup kite_tests

#include "core/codec/frame.h"
#include "core/codec/messages.h"
#include "sim/sim_device.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <map>
#include <set>
#include <utility>
#include <vector>

using ::bridle::MsgType;
using kite::codec::Deframer;
using kite::sim::SimAir;
using kite::sim::SimDevice;

namespace {

/// Channel centres the script's air frames use, so most of them are on a frequency the radio may be on.
constexpr uint32_t CHANNELS[] = {2425000000U, 2450000000U, 2475000000U, 2405000000U};
/// The io 868 MHz channels of the script's `gfsk_raw` frames, and one frequency outside the band.
constexpr uint32_t GFSK_CHANNELS[] = {868250000U, 868950000U, 869850000U, 870500000U};
/// The bit rate of the script's `gfsk_raw` frames, in bit/s: the one of Home IO Control's setup.
constexpr uint32_t GFSK_BITRATE = 38400;
/// The sync word of the script's `gfsk_raw` frames when they have one.
const std::vector<uint8_t> GFSK_SYNC = {0x57, 0xFD, 0x99};
/// Bit 5 of the first byte of an air record: the frame is `gfsk_raw`.
constexpr uint8_t AIR_GFSK_FLAG = 0x20;
/// Preamble bytes per unit of the preamble field of a `gfsk_raw` air record.
constexpr uint16_t GFSK_PREAMBLE_UNIT = 4;
/// The most payload bytes of a `gfsk_raw` air record.
constexpr size_t GFSK_MAX_PAYLOAD_BYTES = 100;
/// Simulated time, in µs, per unit of an `advance` record.
constexpr uint64_t TIME_UNIT_US = 16;
/// How long the script may leave the device to itself at the end, in µs: longer than the longest
/// transmission (a strobe plus its main frame end within about 2.3 s of the command that started it).
constexpr uint64_t FINAL_SETTLE_US = 4000000;

/// The frame delimiter on the wire (spec §2.2).
constexpr uint8_t DELIMITER = 0x00;

/// What a command needs by way of replies once everything is over.
enum class Need : uint8_t {
  NONE,       ///< Nothing is promised (a reset, or a command whose only possible answer is an error).
  AT_MOST_1,  ///< At most one message, an error.
  ONE,        ///< Exactly one message.
  ANY,        ///< At least one (`set_params`: errors and an ack).
};

/// A command sent and not yet judged.
struct Pending {
  uint8_t type{0};  ///< Its `msg_type`.
  Need need{Need::NONE};
  int replies{0};  ///< Messages that named it as `cmd_seq`.
};

/// The harness: a device, what it wrote, and what was asked of it.
class Harness {
 public:
  /// Runs @p data as a script, then the final settle and the judgement.
  void run(const uint8_t *data, size_t size) {
    size_t pos = 0;
    while (pos + 1 < size) {
      const uint8_t op = data[pos] % 8;
      const size_t declared = data[pos + 1];
      pos += 2;
      const size_t len = std::min(declared, size - pos);
      record(op, data + pos, len);
      pos += len;
      collect();
    }
    device_.link(0).set_hold(false);
    device_.link(1).set_hold(false);
    device_.poll();
    for (uint64_t waited = 0; waited < FINAL_SETTLE_US; waited += 10000) {
      device_.clock().advance(10000);
      collect();
    }
    judge();
  }

 private:
  /// One record of the script.
  void record(uint8_t op, const uint8_t *payload, size_t len) {
    switch (op) {
      case 0:
      case 1:  // bytes as they come, on link 0 or 1
        note_raw_commands(op, payload, len);
        device_.link(op).inject(std::vector<uint8_t>(payload, payload + len));
        device_.poll();
        break;
      case 6:
      case 7:  // a command with a valid CRC: msg_type, then the body
        if (len >= 1)
          send_command(op - 6, payload[0], payload + 1, len - 1);
        break;
      case 2: {  // let time pass: up to about a second
        const uint64_t units =
            len >= 2 ? static_cast<uint64_t>(payload[0] | (payload[1] << 8)) : (len == 1 ? payload[0] : 1);
        device_.clock().advance(1 + units * TIME_UNIT_US);
        break;
      }
      case 3:  // a frame on the air: channel, start offset, then a PSDU, or for gfsk_raw a preamble, flags, payload
        if (len >= 4 && (payload[0] & AIR_GFSK_FLAG) != 0) {
          const size_t payload_len = std::min(len - 4, GFSK_MAX_PAYLOAD_BYTES);
          device_.air().add_frame(SimAir::gfsk_frame(GFSK_CHANNELS[payload[0] % 4],
                                                     device_.clock().now_us() + payload[1], GFSK_BITRATE,
                                                     static_cast<uint16_t>(1 + payload[2] * GFSK_PREAMBLE_UNIT),
                                                     (payload[3] & 1) != 0 ? GFSK_SYNC : std::vector<uint8_t>{},
                                                     std::vector<uint8_t>(payload + 4, payload + 4 + payload_len)));
        } else if (len >= 3) {
          const size_t psdu_len = std::min<size_t>(len - 2, 125);
          device_.air().add_frame(SimAir::peer_frame(CHANNELS[payload[0] % 4], device_.clock().now_us() + payload[1],
                                                     std::vector<uint8_t>(payload + 2, payload + 2 + psdu_len),
                                                     (payload[0] & 0x80) != 0, (payload[0] & 0x40) != 0 ? 0xA7 : 0x56));
        }
        break;
      case 4:  // stop or resume the host reading a link
        if (len >= 1) {
          device_.link(payload[0] & 1).set_capacity(payload[0] >> 4);
          device_.link(payload[0] & 1).set_hold((payload[0] & 2) != 0);
          device_.poll();
        }
        break;
      case 5:
        device_.reset_pin();
        boot_seen();
        break;
      default:
        break;
    }
  }

  /// Frames a command with a fresh `seq`, sends it on @p link and remembers what it needs.
  void send_command(size_t link, uint8_t type, const uint8_t *body, size_t len) {
    uint8_t wire[kite::codec::MAX_WIRE];
    next_seq_ = static_cast<uint8_t>(next_seq_ % 255 + 1);  // 1..255, never 0
    const size_t n =
        kite::codec::encode_frame(type, next_seq_, body, std::min(len, kite::codec::MAX_BODY), wire, sizeof(wire));
    if (n == 0)
      return;
    if (trace_)
      std::fprintf(stderr, "> link %zu: command 0x%02x seq %u, %zu body bytes, t=%llu us\n", link, type, next_seq_, len,
                   static_cast<unsigned long long>(device_.clock().now_us()));
    // The bootloader answers nothing and the loader only its own messages on the link it serves (spec §3.3):
    // what is sent to either is not judged.
    const bool tracked = !device_.in_bootloader() && !device_.in_loader();
    if (tracked) {
      const auto key = std::make_pair(link, next_seq_);
      if (pending_.count(key) != 0) {
        ambiguous_.insert(key);  // the seq came round while its command was still open: judge neither
      } else {
        pending_[key] = {type, need_of(type, body, std::min(len, kite::codec::MAX_BODY))};
      }
    }
    // A leading delimiter, as a host resynchronises: raw bytes before may have left a frame half received,
    // and a command glued to it would be one invalid frame, dropped and counted, not a command.
    std::vector<uint8_t> bytes = {0x00};
    bytes.insert(bytes.end(), wire, wire + n);
    note_raw_commands(link, &DELIMITER, 1);  // the delimiter below ends a frame the raw bytes left half received
    device_.link(link).inject(bytes);
    device_.poll();
  }

  /// Marks the `seq` of every valid frame among raw bytes as ambiguous. The fuzzer splices frames of the seeds
  /// into the byte records, and the device answers such a frame like any command: a reply naming a `seq` the
  /// harness sent itself may be the answer to the replay, so neither is judged.
  void note_raw_commands(size_t link, const uint8_t *bytes, size_t len) {
    for (size_t i = 0; i < len; i++) {
      if (raw_deframers_[link].feed(bytes[i]) == Deframer::Result::MESSAGE)
        ambiguous_.insert(std::make_pair(link, raw_deframers_[link].message().seq));
    }
  }

  /// What a command of @p type needs, judged as the dispatcher does: by type, then by whether the body
  /// decodes (a body that does not is answered `malformed`, one reply, whatever the type).
  static Need need_of(uint8_t type, const uint8_t *body, size_t len) {
    const bool known = kite::codec::visit_body(type, body, len, [](const auto &) {});
    switch (static_cast<MsgType>(type)) {
      case MsgType::SOFT_RESET:
      case MsgType::ENTER_BOOTLOADER:
      case MsgType::ENTER_LOADER:
        // A valid one is acked and then reboots (or, for `enter_loader` on a link the loader does not serve, is
        // refused): the boot clears what is pending, so the ack may or may not be matched; one that does not
        // decode is answered `malformed`.
        return known ? Need::AT_MOST_1 : Need::ONE;
      default:
        return Need::ONE;  // every other command, and a type a host may not send, gets exactly one reply
    }
  }

  /// A boot was seen or made: commands sent before it are not judged.
  void boot_seen() {
    pending_.clear();
    ambiguous_.clear();
  }

  /// Reads everything the device wrote and checks it.
  void collect() {
    // A reset can cut a frame short: the bytes already read stay half a frame, and a real host drops them
    // at the next delimiter. Start the deframers afresh, as the host does, so the boot `ready` is judged alone.
    if (device_.boots() != boots_seen_) {
      boots_seen_ = device_.boots();
      for (Deframer &deframer : deframers_)
        deframer = Deframer();
    }
    // A device in its bootloader or its loader has dropped the replies still queued (a command held behind a
    // full queue can send it there long after it was sent): what was sent before is not judged.
    if (device_.in_bootloader() || device_.in_loader())
      boot_seen();
    for (size_t link = 0; link < SimDevice::LINKS; link++) {
      for (const auto &chunk : device_.link(link).take_output()) {
        for (uint8_t byte : chunk.bytes) {
          const Deframer::Result result = deframers_[link].feed(byte);
          if (result == Deframer::Result::INVALID)
            std::abort();  // the device wrote a frame that does not deframe
          if (result == Deframer::Result::MESSAGE)
            check(link, deframers_[link].message());
        }
      }
    }
  }

  /// The oracles that apply to one message the device wrote on @p link.
  void check(size_t link, const kite::codec::Message &message) {
    if (trace_)
      std::fprintf(stderr, "  link %zu: type 0x%02x counter %u body %u bytes, cmd_seq/first byte %u\n", link,
                   message.msg_type, message.seq, message.body_len, message.body_len ? message.body[0] : 0);
    if (message.msg_type < 0x80)
      std::abort();  // a host command type on the way to the host
    if (!kite::codec::visit_body(message.msg_type, message.body, message.body_len, [](const auto &) {}))
      std::abort();  // a message the codec cannot decode
    const bool is_ready = message.msg_type == static_cast<uint8_t>(MsgType::READY);
    const uint8_t cmd_seq = message.body_len >= 1 ? message.body[0] : 0;
    if (is_ready && cmd_seq == 0 && message.seq == 0) {
      boot_seen();
    } else if (expected_counter_[link] >= 0 && message.seq != expected_counter_[link]) {
      std::abort();  // the message counter skipped or repeated a value
    }
    expected_counter_[link] = (message.seq + 1) % 256;
    if (::bridle::is_reply(message.msg_type)) {  // every reply starts with the `cmd_seq` of its command
      const auto it = pending_.find(std::make_pair(link, cmd_seq));
      if (it != pending_.end())
        it->second.replies++;
    }
  }

  /// After the settle: every command that needed replies got the right number.
  void judge() const {
    for (const auto &entry : pending_) {
      if (ambiguous_.count(entry.first) != 0)
        continue;
      const Pending &p = entry.second;
      const bool ok = p.need == Need::NONE || (p.need == Need::AT_MOST_1 && p.replies <= 1) ||
                      (p.need == Need::ONE && p.replies == 1) || (p.need == Need::ANY && p.replies >= 1);
      if (!ok) {
        std::fprintf(stderr, "fuzz_dispatcher: command 0x%02x (link %zu, seq %u) needs %d, got %d replies\n", p.type,
                     entry.first.first, entry.first.second, static_cast<int>(p.need), p.replies);
        std::abort();  // a command was answered the wrong number of times
      }
    }
  }

  bool trace_{std::getenv("KITE_FUZZ_TRACE") !=
              nullptr};                       ///< Print every message the device wrote (debugging a crash).
  SimDevice device_;                          ///< The device under test.
  Deframer deframers_[SimDevice::LINKS];      ///< Per link: what the device wrote.
  Deframer raw_deframers_[SimDevice::LINKS];  ///< Per link: the raw bytes the script sent, to spot replayed frames.
  int expected_counter_[SimDevice::LINKS] = {
      -1, -1};  ///< Per link: the counter of the next message, or -1 before the first.
  std::map<std::pair<size_t, uint8_t>, Pending> pending_;  ///< Commands sent since the last boot, by (link, seq).
  std::set<std::pair<size_t, uint8_t>> ambiguous_;         ///< Keys whose seq was reused while open.
  uint32_t boots_seen_{0};                                 ///< SimDevice::boots() at the last collect().
  uint8_t next_seq_{0};                                    ///< The seq of the last command sent.
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  Harness harness;
  harness.run(data, size);
  return 0;
}
