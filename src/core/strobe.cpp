/// @file strobe.cpp
/// @brief The strobe scheduler (see the header).
/// @ingroup kite_core

#include "core/strobe.h"

#include "core/time.h"

#include <algorithm>
#include <cassert>
#include <cstring>

namespace kite::core {

int64_t Strobe::slot_rel_ns_(uint32_t k) const {
  return -(static_cast<int64_t>(plan_.main_gap_ns) + (static_cast<int64_t>(plan_.count - 1 - k) * plan_.period_ns));
}

void Strobe::start(const codec::Strobe &strobe, const hal::TxRequest &main, std::optional<uint32_t> t_main_start_us) {
  assert(strobe.frame_len <= STROBE_TEMPLATE_MAX && main.len <= TX_PAYLOAD_MAX);
  plan_ = strobe;
  std::memcpy(template_, strobe.frame, strobe.frame_len);
  plan_.frame = template_;
  main_ = main;
  std::memcpy(payload_, main.psdu, main.len);
  main_.psdu = payload_;
  cca_pending_ = main.cca;
  cca_threshold_dbm_ = main.cca_threshold_dbm;
  main_.cca = false;  // goes out with the first frame sent, see issue_next_()
  sent_ = 0;
  late_ = 0;
  next_slot_ = 0;
  if (t_main_start_us.has_value()) {
    t_main_start_us_ = *t_main_start_us;
  } else {
    // The earliest T_main whose first slot still starts as soon as the radio can: rounding the
    // train's length up keeps that slot from falling before the earliest start.
    const int64_t train_ns = -slot_rel_ns_(0);
    const auto train_us = static_cast<uint32_t>((train_ns + NS_PER_US - 1) / NS_PER_US);
    t_main_start_us_ = platform_.now_us() + hal_.info().tx_lead_us() + train_us;
  }
  issue_next_();
}

Strobe::Progress Strobe::on_frame_done() {
  assert(active());
  if (phase_ == Phase::MAIN) {
    phase_ = Phase::IDLE;
    return Progress::MAIN_DONE;
  }
  sent_++;
  issue_next_();
  return Progress::SLOT_DONE;
}

void Strobe::patch_counter_(uint32_t start_us) {
  assert(plan_.counter_offset + plan_.counter_width <= plan_.frame_len);  // the dispatcher checked
  // From the start actually asked for, so a slot that is late shows as a jump in the countdown.
  const int64_t remaining_ns = us_to_ns(signed_diff_us(t_main_start_us_, start_us));
  const int64_t counter = floor_div(remaining_ns, plan_.counter_unit_ns) + plan_.counter_adjust;
  // Big-endian in `counter_width` bytes; a value that does not fit keeps its low bytes.
  for (uint8_t i = 0; i < plan_.counter_width; i++) {
    const unsigned shift = 8U * (plan_.counter_width - 1U - i);
    template_[plan_.counter_offset + i] = static_cast<uint8_t>(static_cast<uint64_t>(counter) >> shift);
  }
}

void Strobe::issue_next_() {
  const uint32_t earliest_us = platform_.now_us() + hal_.info().tx_lead_us();
  const int64_t period = plan_.period_ns;

  // Skip the slots that would start more than half a period after their plan, however many:
  // slot k is late by E0 - k * period, with E0 measured from slot 0, so the first slot that is
  // not is the smallest k with 2 * (E0 - k * period) <= period.
  const int64_t earliest_rel_ns = us_to_ns(signed_diff_us(earliest_us, t_main_start_us_));
  const int64_t late_ns_slot0 = earliest_rel_ns - slot_rel_ns_(0);
  int64_t first = next_slot_;
  if ((2 * late_ns_slot0) - period > 0)
    first = std::max<int64_t>(first, ((2 * late_ns_slot0) - period + (2 * period) - 1) / (2 * period));
  const auto usable = static_cast<uint32_t>(std::min<int64_t>(first, plan_.count));
  late_ = static_cast<uint16_t>(late_ + (usable - next_slot_));
  next_slot_ = usable;

  hal::TxRequest request = main_;
  if (next_slot_ < plan_.count) {
    const uint32_t planned_us = add_us(t_main_start_us_, ns_to_us_rounded(slot_rel_ns_(next_slot_)));
    request.start_us = is_before(planned_us, earliest_us) ? earliest_us : planned_us;
    patch_counter_(request.start_us);
    request.psdu = template_;
    request.len = plan_.frame_len;
    request.preamble_bytes = 0;  // the profile's default, whatever the main frame uses
    request.then_rx = false;     // between strobe frames the radio must stay ready to transmit
    next_slot_++;
    phase_ = Phase::SLOT;
  } else {
    request.start_us = is_before(t_main_start_us_, earliest_us) ? earliest_us : t_main_start_us_;
    phase_ = Phase::MAIN;
  }
  request.cca = cca_pending_;
  request.cca_threshold_dbm = cca_threshold_dbm_;
  cca_pending_ = false;
  hal_.transmit(request);
}

}  // namespace kite::core
