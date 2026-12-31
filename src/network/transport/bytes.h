// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes the numbers of umbra's messages as bytes, and reads them back. Each
// number crosses the network with its lowest byte first, which is called
// little-endian (include/umbra/network/transport/frame.h). Every machine that
// umbra builds for keeps numbers in memory in the same order. So each number is
// copied as it lies in memory, and the static_assert below holds umbra to that.

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <span>
#include <type_traits>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

static_assert(std::endian::native == std::endian::little);

// Writes `value` into the first sizeof(T) bytes of `out`, little-endian.
template <typename T>
  requires std::is_trivially_copyable_v<T>
void PutBytes(const T& value, std::span<std::byte, sizeof(T)> out) {
  std::ranges::copy(std::as_bytes(std::span(&value, 1)), out.begin());
}

// Reads a T from its little-endian bytes, `bytes`.
template <typename T>
  requires std::is_trivially_copyable_v<T>
[[nodiscard]] T GetBytes(std::span<const std::byte, sizeof(T)> bytes) {
  std::array<std::byte, sizeof(T)> raw{};
  std::ranges::copy(bytes, raw.begin());
  return std::bit_cast<T>(raw);
}

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
