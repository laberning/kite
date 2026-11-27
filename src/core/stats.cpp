/// @file stats.cpp
/// @brief Counter encoding for `stats`.
/// @ingroup kite_core

#include "core/stats.h"

#include "core/codec/byte_io.h"

namespace kite::core {

void Stats::encode(uint32_t uptime_ms, uint8_t (&out)[WIRE_BYTES]) const {
  codec::ByteWriter w(out, sizeof(out));
  w.u32(rx_ok);
  w.u32(rx_fcs_bad);
  w.u32(rx_abort);
  w.u32(rx_overflow);
  w.u32(tx_ok);
  w.u32(tx_err);
  w.u32(link_err);
  w.u32(uptime_ms);
  w.u32(log_dropped);
  w.u32(rx_short);
}

}  // namespace kite::core
