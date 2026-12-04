/// @file startup.cpp
/// @brief The loader's vector table and reset handler.
/// @ingroup kite_loader
///
/// The Adafruit bootloader starts the image at the application start with the stack pointer and reset handler of the
/// first two words there, so the table below is what it finds. There is no C runtime: the loader has no initialised
/// or zeroed globals (`loader.ld` asserts that), so reset goes straight to loader_main(). The table holds the Cortex-M4
/// core exceptions only: the loader enables no external interrupt, and loader_main() disables all of them first.

#include "layout.h"

#include <nrf.h>

namespace kite::loader {
/// The loader's main: boot decision, then the application or the update protocol. Never returns.
[[noreturn]] void loader_main();
}  // namespace kite::loader

namespace {

/// Where an exception the loader does not expect ends up: a reset. A loader that stopped here would be a board that
/// needs USB; one that resets comes back in loader mode (or starts the application), and the bootloader's own
/// double-reset rule still applies to a host that pulses the reset pin.
[[noreturn]] void trap() { NVIC_SystemReset(); }

}  // namespace

// The loader has no heap and nothing deletes: the destructor of hal::LinkHal is virtual, so every class that implements
// it carries a deleting destructor that names operator delete, and the C library's one would pull in malloc and its
// writable state, which the loader (linked without a C runtime) cannot have. These end in a reset like any other
// fault.
void operator delete(void *) noexcept { trap(); }
void operator delete(void *, unsigned) noexcept { trap(); }

extern "C" {

/// Reset entry: nothing to initialise.
[[noreturn]] void loader_reset_handler() { kite::loader::loader_main(); }

/// The Cortex-M4 core exceptions (initial stack pointer, then the vectors numbered 1 to 15).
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
