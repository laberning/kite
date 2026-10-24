#pragma once

/// @file vectors.h
/// @brief Look up a spec vector by name, so a test can compare its output with the bytes the spec
/// pins.
/// @ingroup kite_tests

#include "bridle_vectors.h"

#include <gtest/gtest.h>

#include <cstring>
#include <vector>

namespace kite::test {

/// The vector called @p name in `vectors.yaml`; the test fails at the call site when absent.
inline const bridle::Vector &vector_named(const char *name) {
  for (const bridle::Vector &v : bridle::VECTORS) {
    if (std::strcmp(v.name, name) == 0)
      return v;
  }
  static const bridle::Vector missing{};
  ADD_FAILURE() << "no spec vector named " << name;
  return missing;
}

/// The body of a valid vector: its decoded bytes without msg_type, seq and CRC.
inline std::vector<uint8_t> vector_body(const char *name) {
  const bridle::Vector &v = vector_named(name);
  if (v.decoded == nullptr)
    return {};
  return std::vector<uint8_t>(v.decoded + 2, v.decoded + v.decoded_len - 2);
}

}  // namespace kite::test
