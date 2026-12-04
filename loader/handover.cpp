/// @file handover.cpp
/// @brief Starting the application that is linked behind the loader.
/// @ingroup kite_loader

#include "handover.h"

#include "layout.h"
#include "nrf_error.h"
#include "nrf_sdm.h"

namespace kite::loader {

namespace {

/// NVIC Interrupt Clear-Enable Register 0 (ARMv7-M architecture reference manual, B3.4): one bit per interrupt, write 1
/// to disable. The nRF52840 has 48 external interrupts, so two registers cover them.
constexpr uint32_t kNvicIcer = 0xE000E180;
/// NVIC Interrupt Clear-Pending Register 0: write 1 to clear a pending interrupt.
constexpr uint32_t kNvicIcpr = 0xE000E280;
/// Number of 32-interrupt NVIC register words to clear.
constexpr uint32_t kNvicWords = 2;

/// Thumb state bit of a branch target (bit 0).
constexpr uint32_t kThumbBit = 1;

/// Disables and un-pends every interrupt, so nothing the loader or the bootloader left armed reaches the application's
/// table before the application has set itself up (the bootloader does the same before it jumps).
void quiesce_interrupts() {
  for (uint32_t word = 0; word < kNvicWords; ++word) {
    *reinterpret_cast<volatile uint32_t *>(kNvicIcer + 4 * word) = 0xFFFFFFFFu;
    *reinterpret_cast<volatile uint32_t *>(kNvicIcpr + 4 * word) = 0xFFFFFFFFu;
  }
}

/// Stops the CPU for good: the state of a loader that cannot start the application.
[[noreturn]] void stay() {
  for (;;) {
    asm volatile("wfi");
  }
}

}  // namespace

bool is_startable(const ApplicationHeader &header) {
  const bool stack_ok = header.initial_sp > kRamStart && header.initial_sp <= kRamEnd && (header.initial_sp & 3u) == 0;
  const uint32_t handler = header.reset_handler & ~kThumbBit;
  const bool handler_ok = (header.reset_handler & kThumbBit) != 0 && handler >= kAppOrigin && handler < kFlashEnd;
  return stack_ok && handler_ok;
}

ApplicationHeader read_application_header() {
  const volatile auto *words = reinterpret_cast<const volatile uint32_t *>(kAppOrigin);
  return ApplicationHeader{words[0], words[1]};
}

void start_application() {
  const ApplicationHeader header = read_application_header();
  if (!is_startable(header)) {
    stay();
  }
  quiesce_interrupts();
  // The SVC goes through the MBR's table to the SoftDevice (VTOR is 0), which needs PRIMASK clear, as it is at reset.
  if (sd_softdevice_vector_table_base_set(kAppOrigin) != NRF_SUCCESS) {
    stay();
  }
  // Load the application's stack pointer and branch to its reset handler; the thread keeps running on the main stack.
  asm volatile("msr msp, %0\n"
               "bx  %1\n"
               :
               : "r"(header.initial_sp), "r"(header.reset_handler)
               : "memory");
  __builtin_unreachable();
}

}  // namespace kite::loader
