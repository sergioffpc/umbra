// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What each rule of the change set check answers. The answer is empty when the
// rule holds. Otherwise it is an error, whose message names the prim and what
// is wrong with it. This file also holds the one rule that every kind of prim
// shares: that its arrays are aligned.

#pragma once

#include <bit>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation::internal {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The answer of a rule: empty when it holds, and otherwise the error of what is
// wrong. The error is kInternal, since a wrong change set is a mistake of
// umbra's own code (include/umbra/base/core/error.h).
using Checked = std::expected<void, Error>;

// The answer of a rule that is broken. `message` names the prim, and says what
// is wrong with it.
inline std::unexpected<Error> Inconsistent(std::string message) {
  return std::unexpected(Error(ErrorCode::kInternal, std::move(message)));
}

// Whether `numbers` is aligned: its first byte is at an address that is a
// multiple of kBufferAlignment, 16 bytes. The address 32 is aligned, and 36 is
// not. The ray-tracing libraries read an array in place only from such an
// address (include/umbra/contract/prim/render_data.h). An empty array has no
// first byte, so it counts as aligned.
template <typename T>
bool IsAligned(std::span<const T> numbers) {
  return numbers.empty() || std::bit_cast<std::uintptr_t>(numbers.data()) %
                                    contract::prim::kBufferAlignment ==
                                0;
}

// Checks that `numbers` is aligned. The message names the array by `owner`, its
// prim, and `what`, its name within the prim.
template <typename T>
Checked CheckAligned(std::span<const T> numbers, std::string_view owner,
                     std::string_view what) {
  if (!IsAligned(numbers)) {
    return Inconsistent(std::format("{}: its {} are not aligned to {} bytes",
                                    owner, what,
                                    contract::prim::kBufferAlignment));
  }
  return {};
}

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
