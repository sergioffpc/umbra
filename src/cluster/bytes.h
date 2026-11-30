// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The protocol's integers as bytes: every one is little-endian
// (include/umbra/cluster/frame.h), the byte order of every host umbra
// builds for, so each is copied as it lies in memory, with no swap.

#ifndef UMBRA_CLUSTER_BYTES_H_
#define UMBRA_CLUSTER_BYTES_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <span>
#include <type_traits>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

static_assert(std::endian::native == std::endian::little);

// Writes `value` into the first sizeof(T) bytes of `out`, little-endian.
template <typename T>
  requires std::is_trivially_copyable_v<T>
void PutBytes(const T& value, std::span<std::byte, sizeof(T)> out) {
  std::ranges::copy(std::as_bytes(std::span(&value, 1)), out.begin());
}

// The T whose little-endian bytes are `bytes`.
template <typename T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] T GetBytes(std::span<const std::byte, sizeof(T)> bytes) {
  std::array<std::byte, sizeof(T)> raw{};
  std::ranges::copy(bytes, raw.begin());
  return std::bit_cast<T>(raw);
}

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_BYTES_H_
