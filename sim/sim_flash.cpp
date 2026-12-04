/// @file sim_flash.cpp
/// @brief The failing flash (see the header).
/// @ingroup kite_sim

#include "sim/sim_flash.h"

#include <algorithm>
#include <cstring>

namespace kite::sim {

using loader::kErasedByte;
using loader::kPageBytes;
using loader::kWordBytes;

SimFlash::SimFlash(uint32_t base, uint32_t pages)
    : base_(base),
      cells_(static_cast<size_t>(pages) * kPageBytes, kErasedByte),
      written_(static_cast<size_t>(pages) * kPageBytes / kWordBytes, 0) {}

bool SimFlash::inside_(uint32_t address, size_t length) const {
  return address >= base_ && length <= cells_.size() && address - base_ <= cells_.size() - length;
}

const uint8_t *SimFlash::read(uint32_t address) const { return cells_.data() + index_(address); }

void SimFlash::inject_fault(uint32_t operation, FaultKind kind, FaultPoint point) {
  fault_armed_ = true;
  fault_operation_ = operations_ + operation;
  fault_kind_ = kind;
  fault_point_ = point;
}

void SimFlash::clear_fault() {
  fault_armed_ = false;
  operations_ = 0;
}

bool SimFlash::next_operation_faulty_(FaultKind &kind, FaultPoint &point) {
  const uint32_t number = operations_++;
  if (!fault_armed_ || number != fault_operation_)
    return false;
  fault_armed_ = false;
  kind = fault_kind_;
  point = fault_point_;
  return true;
}

size_t SimFlash::words_done_(FaultPoint point, size_t words) {
  switch (point) {
    case FaultPoint::NOTHING:
      return 0;
    case FaultPoint::HALF:
      return words / 2;
    case FaultPoint::ALL_BUT_LAST:
      return words == 0 ? 0 : words - 1;
  }
  return 0;
}

void SimFlash::provision(uint32_t address, const uint8_t *data, size_t length) {
  std::memcpy(cells_.data() + index_(address), data, length);
  for (size_t w = index_(address) / kWordBytes; w < (index_(address) + length + kWordBytes - 1) / kWordBytes; w++)
    written_[w] = 1;
}

bool SimFlash::erase_page(uint32_t address) {
  if (!inside_(address, kPageBytes) || address % kPageBytes != 0)
    return false;
  FaultKind kind = FaultKind::FAIL;
  FaultPoint point = FaultPoint::NOTHING;
  if (dead_) {
    operations_++;
    return false;
  }
  const bool faulty = next_operation_faulty_(kind, point);
  const size_t first = index_(address);
  const size_t words = kPageBytes / kWordBytes;
  const size_t done = faulty ? words_done_(point, words) : words;
  std::fill(cells_.begin() + static_cast<std::ptrdiff_t>(first),
            cells_.begin() + static_cast<std::ptrdiff_t>(first + done * kWordBytes), kErasedByte);
  std::fill(written_.begin() + static_cast<std::ptrdiff_t>(first / kWordBytes),
            written_.begin() + static_cast<std::ptrdiff_t>(first / kWordBytes + done), 0);
  if (faulty && done < words && point != FaultPoint::NOTHING) {
    // The word being erased when the power went: its cells are neither the old data nor erased.
    std::fill_n(cells_.begin() + static_cast<std::ptrdiff_t>(first + done * kWordBytes), kWordBytes, kGarbage);
  }
  if (!faulty) {
    erase_count_++;
    return true;
  }
  dead_ = kind == FaultKind::POWER_LOSS;
  return false;
}

void SimFlash::program_(uint32_t address, const uint8_t *data, size_t first, size_t last) {
  for (size_t w = first; w < last; w++) {
    const size_t at = index_(address) + w * kWordBytes;
    if (written_[at / kWordBytes] != 0)
      rewritten_words_++;
    written_[at / kWordBytes] = 1;
    for (size_t b = 0; b < kWordBytes; b++)
      cells_[at + b] = static_cast<uint8_t>(cells_[at + b] & data[w * kWordBytes + b]);  // cells only go from 1 to 0
  }
}

bool SimFlash::write_words(uint32_t address, const uint8_t *data, size_t length) {
  if (!inside_(address, length) || address % kWordBytes != 0 || length % kWordBytes != 0)
    return false;
  if (dead_) {
    operations_++;
    return false;
  }
  FaultKind kind = FaultKind::FAIL;
  FaultPoint point = FaultPoint::NOTHING;
  const bool faulty = next_operation_faulty_(kind, point);
  const size_t words = length / kWordBytes;
  const size_t done = faulty ? words_done_(point, words) : words;
  program_(address, data, 0, done);
  if (!faulty)
    return true;
  if (done < words && point != FaultPoint::NOTHING) {
    // The word being written when the power went has only some of its bits programmed: the low half of the new word.
    const size_t at = index_(address) + done * kWordBytes;
    written_[at / kWordBytes] = 1;
    for (size_t b = 0; b < kWordBytes / 2; b++)
      cells_[at + b] = static_cast<uint8_t>(cells_[at + b] & data[done * kWordBytes + b]);
  }
  dead_ = kind == FaultKind::POWER_LOSS;
  return false;
}

}  // namespace kite::sim
