#pragma once

/// @file reading_deadline.h
/// @brief How long the core lets a `get_rssi` stay open before it declares the radio faulty (spec §3.1: the reply
/// comes within the profile's bound, and a radio that cannot take a reading answers `error(radio_fault)`).
/// @ingroup kite_core

#include "bridle_protocol.h"

#include <cstdint>

namespace kite::core::reading {

/// True while the bound figures below are stand-ins rather than the specification's. A release image is refused while
/// this is true (`scripts/release_files.py` reads this line), so a stand-in never ships. The figures below are the
/// release's `GET_RSSI_REPLY_US`, so it is false.
static constexpr bool BOUNDS_ARE_PLACEHOLDERS = false;

/// The `get_rssi` reply bound of the 802.15.4 profile, in µs: the command's last byte in to the reply queued (spec §4
/// table, generated as `GET_RSSI_REPLY_US`).
static constexpr uint32_t BOUND_802154_US = bridle::profile_ieee802154_oqpsk_250k::GET_RSSI_REPLY_US;
/// The `get_rssi` reply bound of the `gfsk_raw` profile, in µs (spec §4 table, generated as `GET_RSSI_REPLY_US`).
static constexpr uint32_t BOUND_GFSK_US = bridle::profile_gfsk_raw::GET_RSSI_REPLY_US;

/// What the core adds before it gives up on a reading, in µs. The bound is the specification's (measured maximum
/// on the bench plus its own margin); the margin here is for what a bench run may not have met at its worst: a reading
/// the SX1262 port takes from its main loop waits for the rest of the pass it falls in, and a pass that handles a
/// received frame (reading it out over SPI, restarting the receiver) or formats log lines takes a few hundred µs (the
/// window in docs/architecture.md). Too short a margin turns a slow pass into a lost radio; too long one only delays
/// the fault of a port that never answers. A host whose own timeout (the bound plus its transit, spec §3.1) runs out
/// first gets the `radio_fault` after it, for a command it has given up on. A few main-loop passes, not a measured
/// figure.
static constexpr uint32_t MARGIN_US = 2000;

/// The bound of @p profile, in µs.
constexpr uint32_t bound_us(bridle::PhyProfile profile) {
  return profile == bridle::PhyProfile::GFSK_RAW ? BOUND_GFSK_US : BOUND_802154_US;
}

/// The time an open reading of a radio of @p profile may take before it is a fault, in µs: the profile's bound, plus
/// @p extension_us, plus MARGIN_US. @p extension_us is the time the radio's port needs to take a reading
/// (hal::RadioInfo::rssi_ready_us), the most a reading may extend a scan's dwell (spec §3.1). The specification keeps
/// the reply within the bound in that case too; the core adds the extension so that its deadline also holds for a scan
/// case the bound's measurement did not meet at its longest.
constexpr uint32_t deadline_us(bridle::PhyProfile profile, uint32_t extension_us) {
  return bound_us(profile) + extension_us + MARGIN_US;
}

/// The `radio_fault` code the core reports for a reading that stayed open past its deadline. Chip-specific codes are
/// small numbers (a port's own); this one is in the high range so that it cannot be taken for one.
static constexpr uint16_t FAULT_READING_OVERDUE = 0x8001;

}  // namespace kite::core::reading
