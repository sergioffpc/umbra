// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a rule of the change set check gives: nothing when it holds, or the
// kInternal error that names the prim and the inconsistency.

#pragma once

#include <bit>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::internal {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The result of a check: empty when it passes, else a kInternal error that
// names the prim and the inconsistency.
using Checked = std::expected<void, Error>;

// The error of an inconsistency of the change set.
inline std::unexpected<Error> Inconsistent(std::string message) {
  return std::unexpected(Error(ErrorCode::kInternal, std::move(message)));
}

// Whether `numbers` starts at a multiple of kBufferAlignment; an empty array
// starts nowhere.
template <typename T>
bool IsAligned(std::span<const T> numbers) {
  return numbers.empty() ||
         std::bit_cast<std::uintptr_t>(numbers.data()) % kBufferAlignment == 0;
}

// Fails, naming `owner` and `what`, when `numbers` is not aligned.
template <typename T>
Checked CheckAligned(std::span<const T> numbers, std::string_view owner,
                     std::string_view what) {
  if (!IsAligned(numbers)) {
    return Inconsistent(std::format("{}: its {} are not aligned to {} bytes",
                                    owner, what, kBufferAlignment));
  }
  return {};
}

}  // namespace umbra::device::internal

UMBRA_ASSUME_NONNULL_END
