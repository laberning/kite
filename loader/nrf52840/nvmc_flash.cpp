/// @file nvmc_flash.cpp
/// @brief The NVMC flash of the loader (see the header).
/// @ingroup kite_loader

#include "nvmc_flash.h"

#include <nrf.h>

#include <cstring>

namespace kite::loader {

namespace {

/// Waits until the NVMC has finished the operation it was given.
void wait_ready() {
  while (NRF_NVMC->READY == NVMC_READY_READY_Busy) {
  }
}

/// Puts the NVMC in write or erase mode for its lifetime and back to read-only after, so no stray store to flash
/// can ever write it.
class NvmcMode {
 public:
  /// Selects @p mode (`NVMC_CONFIG_WEN_Wen` or `NVMC_CONFIG_WEN_Een`).
  explicit NvmcMode(uint32_t mode) {
    NRF_NVMC->CONFIG = mode;
    wait_ready();
  }
  NvmcMode(const NvmcMode &) = delete;
  NvmcMode &operator=(const NvmcMode &) = delete;
  ~NvmcMode() {
    NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
    wait_ready();
  }
};

}  // namespace

bool NvmcFlash::erase_page(uint32_t address) {
  if (!window_.allows_erase(address))
    return false;
  {
    NvmcMode mode(NVMC_CONFIG_WEN_Een);
    NRF_NVMC->ERASEPAGE = address;
    wait_ready();
  }
  const uint8_t *page = read(address);
  for (uint32_t i = 0; i < kPageBytes; ++i) {
    if (page[i] != kErasedByte)
      return false;
  }
  return true;
}

bool NvmcFlash::write_words(uint32_t address, const uint8_t *data, size_t length) {
  if (!window_.allows_write(address, length))
    return false;
  {
    NvmcMode mode(NVMC_CONFIG_WEN_Wen);
    for (size_t offset = 0; offset < length; offset += kWordBytes) {
      uint32_t word;
      std::memcpy(&word, data + offset, kWordBytes);  // data may not be word aligned
      *reinterpret_cast<volatile uint32_t *>(address + offset) = word;
      wait_ready();
    }
  }
  return std::memcmp(read(address), data, length) == 0;
}

const uint8_t *NvmcFlash::read(uint32_t address) const { return reinterpret_cast<const uint8_t *>(address); }

}  // namespace kite::loader
