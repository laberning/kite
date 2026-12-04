#pragma once

/// @file flash.h
/// @brief The flash the loader works on, as the loader's logic sees it, and the layout of its areas.
/// @ingroup kite_loader

#include <cstddef>
#include <cstdint>

namespace kite::loader {

/// Smallest unit that can be erased (nRF52840: 4 KB).
static constexpr uint32_t kPageBytes = 4096;
/// Smallest unit that can be written (nRF52840: a 32-bit word, aligned). A word is written once between two erases.
static constexpr uint32_t kWordBytes = 4;
/// The value an erased flash byte reads as.
static constexpr uint8_t kErasedByte = 0xFF;

/// @brief Where the loader's data lives in flash, as absolute addresses. The loader's own code is not part of it:
/// nothing here ever touches it.
struct FlashLayout {
  uint32_t state_origin{0};  ///< The state page: one page, page aligned, holding the record of the valid application.
  uint32_t app_origin{0};    ///< First byte of the application, page aligned: right behind the state page.
  uint32_t app_bytes{0};     ///< Flash available to the application, a whole number of pages: the longest it may be.

  /// True when the three values describe a usable layout: aligned to pages, the state page right in front of the
  /// application, an application area of at least one page.
  [[nodiscard]] constexpr bool valid() const {
    return state_origin % kPageBytes == 0 && app_origin == state_origin + kPageBytes && app_bytes % kPageBytes == 0 &&
           app_bytes >= kPageBytes;
  }
};

/// @brief The flash as the logic of the loader uses it: erase a page, write words, read through the address space.
///
/// Addresses are absolute. An operation that fails (`false`) may have changed the flash partly, as a real erase
/// or write that is cut off does; the loader never relies on a failed or interrupted operation leaving anything
/// as it was, only on a record being valid when all of it was written (see state_record.h). Not copyable
/// through the interface and not deleted through it: the owner holds the concrete object.
class Flash {
 public:
  /// Erases the page that starts at @p address (page aligned), so all its bytes read `kErasedByte`.
  /// @return false when the flash did not take it.
  virtual bool erase_page(uint32_t address) = 0;

  /// Writes @p length bytes at @p address, both multiples of `kWordBytes`, to words that are erased. Words are written
  /// in ascending order. @return false when the flash did not take it.
  virtual bool write_words(uint32_t address, const uint8_t *data, size_t length) = 0;

  /// The bytes at @p address as they read now; the flash is part of the address space. Valid for as long as the
  /// flash lives; a later erase or write shows in what it points to.
  [[nodiscard]] virtual const uint8_t *read(uint32_t address) const = 0;

 protected:
  Flash() = default;
  Flash(const Flash &) = default;
  Flash &operator=(const Flash &) = default;
  ~Flash() = default;  // not virtual: no code deletes through a Flash (the loader has no heap)
};

}  // namespace kite::loader
