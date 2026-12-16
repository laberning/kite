#pragma once

/// @file control.h
/// @brief The simulator's control channel (spec §11.1): requests in, the messages the co-processor
/// wrote and the answer out, all as lines of text.
/// @ingroup kite_sim

#include "core/codec/frame.h"
#include "sim/lead_counter.h"
#include "sim/sim_air.h"
#include "sim/sim_device.h"
#include "sim/trace.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kite::sim {

/// @brief One request of the control channel, parsed.
struct Request {
  /// What is asked.
  enum class Kind : uint8_t {
    NOW,         ///< `now`
    ADVANCE,     ///< `advance US [stop]`
    RESET,       ///< `reset`
    HOLD,        ///< `hold LINK on [BYTES]` or `hold LINK off`
    LINK_CLOSE,  ///< `link_close LINK`
    LINK_OPEN,   ///< `link_open LINK`
    AIR,         ///< `air JSON`
    AIR_LOG,     ///< `air_log`
  };
  Kind kind{Kind::NOW};  ///< The request.
  uint64_t us{0};        ///< ADVANCE: µs to run, at least 1.
  bool stop{false};      ///< ADVANCE: end at the first message written on a link.
  size_t link{0};        ///< HOLD, LINK_CLOSE, LINK_OPEN: 0 or 1.
  bool on{false};        ///< HOLD: the host stops (true) or resumes (false) reading.
  size_t capacity{0};    ///< HOLD on: outbound buffer in bytes.
  SimAir::Frame frame;   ///< AIR: the frame, without its id.
};

/// Parses one request line. @return false, with the reason in @p error, for a line that is not a
/// request of spec §11.1 or whose values are out of range; nothing about the simulator is checked
/// here (a frame in the past is Control's to refuse).
bool parse_request(const std::string &line, Request &out, std::string &error);

/// @brief Runs requests on a SimDevice and turns what the device wrote into `frame` lines.
///
/// Every reply is the messages the co-processor wrote meanwhile, one `frame LINK T HEX LEAD` line each
/// (HEX the decoded message, T the µs it was written at, LEAD the `0x00` bytes written in front of it, see
/// LeadCounter), then the request's own data lines, then `ok`; a request that fails is answered with one line
/// `error TEXT` and changes nothing.
///
/// The host's bytes reach the device through host_bytes(), which also records each valid host
/// command in the trace. What the device writes is deframed here, because the runner wants
/// messages with times, not a stream.
class Control {
 public:
  /// A control channel on @p device; every message in either direction is also written to
  /// @p trace when it is not null.
  Control(SimDevice &device, Trace *trace) : device_(device), trace_(trace) {}

  /// Bytes the host wrote to @p link: put them where the core reads, and trace the valid commands.
  void host_bytes(size_t link, const uint8_t *data, size_t len);

  /// Answers one request line: the lines of the reply, the last being `ok` or the only being `error TEXT`.
  std::vector<std::string> handle(const std::string &line);

 private:
  /// Runs @p request; appends its data lines to @p out. @return an error text, or empty.
  std::string execute_(const Request &request, std::vector<std::string> &out);
  /// Appends a `frame` line for every message the device wrote since the last call, and traces them.
  void collect_frames_(std::vector<std::string> &out);

  SimDevice &device_;                                   ///< What is driven.
  Trace *trace_;                                        ///< Where messages are recorded, or null.
  codec::Deframer host_deframers_[SimDevice::LINKS];    ///< Per link: the host's stream, for the trace.
  codec::Deframer device_deframers_[SimDevice::LINKS];  ///< Per link: the device's stream, into messages.
  LeadCounter device_leads_[SimDevice::LINKS];          ///< Per link: the delimiters the device wrote in front of each.
};

}  // namespace kite::sim
