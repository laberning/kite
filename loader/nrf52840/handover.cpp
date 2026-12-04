/// @file handover.cpp
/// @brief Starting the application that is linked behind the loader.
/// @ingroup kite_loader

#include "handover.h"

#include "nrf.h"
#include "nrf_error.h"
#include "nrf_sdm.h"

namespace kite::loader {

namespace {

/// NVIC registers that hold one bit per interrupt: the nRF52840 has 48 external interrupts, so two words cover them.
constexpr uint32_t kNvicWords = 2;

}  // namespace

void quiesce_interrupts() {
  for (uint32_t word = 0; word < kNvicWords; ++word) {
    NVIC->ICER[word] = 0xFFFFFFFFu;  // write 1 to disable
    NVIC->ICPR[word] = 0xFFFFFFFFu;  // write 1 to clear a pending interrupt
  }
}

ApplicationHeader read_application_header(const Layout &layout) {
  return header_of(reinterpret_cast<const uint8_t *>(layout.app_origin));
}

void start_application(const Layout &layout) {
  const ApplicationHeader header = read_application_header(layout);
  quiesce_interrupts();
  // The SVC goes through the MBR's table to the SoftDevice (VTOR is 0), which needs PRIMASK clear, as the bootloader
  // leaves it for every application it starts (the Arduino core's start-up makes SoftDevice calls too).
  if (sd_softdevice_vector_table_base_set(layout.app_origin) != NRF_SUCCESS)
    return;
  // Load the application's stack pointer and branch to its reset handler; the thread keeps running on the main stack.
  asm volatile("msr msp, %0\n"
               "bx  %1\n"
               :
               : "r"(header.initial_sp), "r"(header.reset_handler)
               : "memory");
  __builtin_unreachable();
}

}  // namespace kite::loader
