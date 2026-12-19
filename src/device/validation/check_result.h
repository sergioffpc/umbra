// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a rule of the change set check gives. It gives nothing when the rule
// holds. Otherwise it gives the kInternal error that names the prim and the
// inconsistency.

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

// The result of a check. It is empty when the check passes. Otherwise it is
// a kInternal error that names the prim and the inconsistency.
using Checked = std::expected<void, Error>;

// The error of an inconsistency of the change set.
inline std::unexpected<Error> Inconsistent(std::string message) {
  return std::unexpected(Error(ErrorCode::kInternal, std::move(message)));
}

// Whether `numbers` starts at a multiple of kBufferAlignment. An empty array
// starts nowhere, so it counts as aligned.
template <typename T>
bool IsAligned(std::span<const T> numbers) {
  return numbers.empty() || std::bit_cast<std::uintptr_t>(numbers.data()) %
                                    contract::prim::kBufferAlignment ==
                                0;
}

// Fails, naming `owner` and `what`, when `numbers` is not aligned.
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
