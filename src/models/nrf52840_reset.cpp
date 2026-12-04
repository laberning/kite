/// @file nrf52840_reset.cpp
/// @brief The reset reason register as a Bridle `reset_cause` (see the header).
/// @ingroup kite_models

#include "models/nrf52840_reset.h"

namespace kite::models::nrf52840 {

bridle::ResetCause reset_cause_from_resetreas(uint32_t resetreas) {
  if ((resetreas & (resetreas::DOG | resetreas::LOCKUP)) != 0)
    return bridle::ResetCause::WATCHDOG;
  if ((resetreas & resetreas::SREQ) != 0)
    return bridle::ResetCause::SOFT;
  if ((resetreas & resetreas::RESETPIN) != 0)
    return bridle::ResetCause::PIN;
  return bridle::ResetCause::POWER_ON;
}

}  // namespace kite::models::nrf52840
