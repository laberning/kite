#pragma once

/// @file sim_flash.h
/// @brief A flash that can fail and lose power at any erase or write: the loader's flash on the host.
/// @ingroup kite_sim

#include "loader/flash.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace kite::sim {

/// @brief The loader's Flash over memory, with the behaviour of the chip's flash that the loader's rules rest on.
///
/// **What it models.** A page erase sets every byte of the page to `0xFF`. A write can only clear bits (a flash cell is
/// programmed from 1 to 0), and a word that was written since its erase must not be written again: the model counts
/// such a second write in rewritten_words(), which the tests expect to stay 0 (the nRF52840 allows a word only a few
/// writes, and the loader writes each once). Reads see the bytes as they are now, like the memory-mapped flash.
///
/// **Faults.** inject_fault() names the number of the erase or write that goes wrong (operations count from 0 since the
/// last clear_fault()), and how it goes wrong:
///
/// - `FAIL`: the operation does part of its work and reports failure, as a flash that signals an error does; later
///   operations work again.
/// - `POWER_LOSS`: the operation does part of its work and the power is gone: it reports failure, and every later
///   operation does nothing and reports failure until power_up(), which the test calls where the device restarts.
///
/// Part of the work (FaultPoint) is none of it, half of it, or all of it but the last word, whose cells are left with
/// a mixture of old and new bits (a write cut off in a word) or, for an erase, as undefined as a page that was cut off
/// while erasing: the model fills the cells it did not finish with a fixed pattern that is neither erased nor the old
/// data, so nothing can accidentally pass for either.
class SimFlash final : public loader::Flash {
 public:
  /// How an injected fault goes wrong.
  enum class FaultKind : uint8_t {
    FAIL,        ///< The operation fails; the flash keeps working.
    POWER_LOSS,  ///< The operation is cut off and nothing works until power_up().
  };
  /// How much of the failing operation took effect.
  enum class FaultPoint : uint8_t {
    NOTHING,       ///< No cell was touched.
    HALF,          ///< The first half of the words were done, the next word is half done.
    ALL_BUT_LAST,  ///< Every word but the last was done, the last is half done.
  };

  /// A flash of @p pages pages starting at the absolute address @p base (page aligned), all erased.
  SimFlash(uint32_t base, uint32_t pages);

  bool erase_page(uint32_t address) override;
  bool write_words(uint32_t address, const uint8_t *data, size_t length) override;
  [[nodiscard]] const uint8_t *read(uint32_t address) const override;

  /// Makes operation number @p operation (0 is the first since the last clear_fault()) go wrong as @p kind, taking
  /// effect as far as @p point says.
  void inject_fault(uint32_t operation, FaultKind kind, FaultPoint point);
  /// Removes an injected fault and restarts the count of operations at 0.
  void clear_fault();
  /// The device has power again after a POWER_LOSS; the cells keep what the loss left in them.
  void power_up() { dead_ = false; }

  /// Erase and write operations since the last clear_fault(), the ones that did nothing for want of power included.
  [[nodiscard]] uint32_t operations() const { return operations_; }
  /// How many words were written while not erased since their last erase (see the class text).
  [[nodiscard]] uint32_t rewritten_words() const { return rewritten_words_; }
  /// How many times a page was erased since the flash was built.
  [[nodiscard]] uint32_t erase_count() const { return erase_count_; }

  /// Puts @p length bytes at @p address without any of the above: how a test or the simulated device provisions what
  /// was in flash before the loader's time (a firmware that was flashed over USB).
  void provision(uint32_t address, const uint8_t *data, size_t length);

 private:
  /// The fill of cells that a cut-off operation left undefined.
  static constexpr uint8_t kGarbage = 0xA5;

  /// Index of the byte at absolute @p address in @ref cells_; the caller keeps it inside the flash.
  [[nodiscard]] size_t index_(uint32_t address) const { return address - base_; }
  /// True when @p address .. @p address + @p length lies inside the flash.
  [[nodiscard]] bool inside_(uint32_t address, size_t length) const;
  /// Decides whether the operation being started is the faulty one; @p fault receives how.
  bool next_operation_faulty_(FaultKind &kind, FaultPoint &point);
  /// Words of an operation of @p words that a fault at @p point completes.
  static size_t words_done_(FaultPoint point, size_t words);
  /// Writes words @p first up to (not including) @p last of @p data to the cells at @p address; no cell is cleared that
  /// was not erased (see rewritten_words()).
  void program_(uint32_t address, const uint8_t *data, size_t first, size_t last);

  uint32_t base_;                                 ///< Absolute address of the first byte.
  std::vector<uint8_t> cells_;                    ///< The bytes.
  std::vector<uint8_t> written_;                  ///< Per word: 1 when written since the last erase of its page.
  uint32_t operations_ = 0;                       ///< Operations since clear_fault().
  bool fault_armed_ = false;                      ///< inject_fault() was called and its operation has not come yet.
  uint32_t fault_operation_ = 0;                  ///< The operation that goes wrong.
  FaultKind fault_kind_ = FaultKind::FAIL;        ///< How.
  FaultPoint fault_point_ = FaultPoint::NOTHING;  ///< How far it gets.
  bool dead_ = false;                             ///< The power is gone: nothing works.
  uint32_t rewritten_words_ = 0;                  ///< See rewritten_words().
  uint32_t erase_count_ = 0;                      ///< See erase_count().
};

}  // namespace kite::sim
