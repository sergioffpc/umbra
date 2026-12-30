// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The words that say what took a device's memory
// (include/umbra/contract/metric/commit_figures.h, HeldText). The kinds are
// sorted by their bytes, largest first. A sort that keeps the order of equal
// kinds gives the same text for the same bytes, every time.

#include "umbra/contract/metric/commit_figures.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <string>

#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.

namespace umbra::contract::metric {

std::string HeldText(const HeldByKind& held,
                     std::optional<base::quantity::Bytes> capacity) {
  std::string text = std::format("{}", held.total());
  if (capacity.has_value()) {
    text += std::format(" of its {}", *capacity);
  }
  std::array<std::size_t, kMemoryKinds> kinds{};
  for (std::size_t kind = 0; kind < kMemoryKinds; ++kind) {
    kinds.at(kind) = kind;
  }
  std::ranges::stable_sort(kinds, [&held](std::size_t left, std::size_t right) {
    return held.bytes.at(left) > held.bytes.at(right);
  });
  std::size_t named = 0;
  for (const std::size_t kind : kinds) {
    if (named == kLargestKinds ||
        held.bytes.at(kind) == base::quantity::Bytes()) {
      break;
    }
    text += std::format("{} {} {}", named == 0 ? ":" : ",",
                        kMemoryKindNames.at(kind), held.bytes.at(kind));
    ++named;
  }
  return text;
}

}  // namespace umbra::contract::metric
