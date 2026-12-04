/// @file startup.cpp
/// @brief The loader's vector table and reset handler.
/// @ingroup kite_loader
///
/// The Adafruit bootloader starts the image at the application start with the stack pointer and reset handler of the
/// first two words there, so the table below is what it finds. There is no C runtime: the loader has no initialised
/// or zeroed globals (`loader.ld` asserts that), so reset goes straight to the hand-over.

#include "handover.h"
#include "layout.h"

namespace {

/// Where an exception the loader does not expect ends up: an endless loop, the loader being too small to report
/// anything.
[[noreturn]] void trap() {
  for (;;) {
  }
}

}  // namespace

extern "C" {

/// Reset entry: nothing to initialise, start the application.
[[noreturn]] void loader_reset_handler() { kite::loader::start_application(); }

/// The Cortex-M4 core exceptions (initial stack pointer, then the vectors numbered 1 to 15). External interrupts are
/// all disabled while the loader runs, so the table stops there.
__attribute__((section(".isr_vector"), used)) const void *const loader_vector_table[16] = {
    reinterpret_cast<const void *>(kite::loader::kRamEnd),  // initial stack pointer
    reinterpret_cast<const void *>(&loader_reset_handler),  // reset
    reinterpret_cast<const void *>(&trap),                  // NMI
    reinterpret_cast<const void *>(&trap),                  // HardFault
    reinterpret_cast<const void *>(&trap),                  // MemManage
    reinterpret_cast<const void *>(&trap),                  // BusFault
    reinterpret_cast<const void *>(&trap),                  // UsageFault
    nullptr,                                                // reserved
    nullptr,                                                // reserved
    nullptr,                                                // reserved
    nullptr,                                                // reserved
    reinterpret_cast<const void *>(&trap),                  // SVCall (never reached: the SVC goes to the SoftDevice)
    reinterpret_cast<const void *>(&trap),                  // DebugMon
    nullptr,                                                // reserved
    reinterpret_cast<const void *>(&trap),                  // PendSV
    reinterpret_cast<const void *>(&trap),                  // SysTick
};

}  // extern "C"
