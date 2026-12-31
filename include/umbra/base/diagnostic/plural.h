// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The word that follows a count in the messages umbra logs. A message says
// "1 mesh" and "3 meshes", never "3 mesh(es)". The code that writes a message
// knows both words, and learns the count only as it runs. Plural picks the word
// that fits the count.

#pragma once

#include <cstddef>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::diagnostic {

// `singular` for a `count` of one, and `plural` otherwise, 0 included:
// "0 prims". The caller gives both forms, since English plurals follow no
// single rule.
[[nodiscard]] constexpr std::string_view Plural(std::size_t count,
                                                std::string_view singular,
                                                std::string_view plural) {
  return count == 1 ? singular : plural;
}

// The word that follows `count`, as above, whatever it counts.
template <quantity::Numbered Tag>
[[nodiscard]] constexpr std::string_view Plural(quantity::Count<Tag> count,
                                                std::string_view singular,
                                                std::string_view plural) {
  return Plural(static_cast<std::size_t>(count.Value()), singular, plural);
}

}  // namespace umbra::base::diagnostic

UMBRA_ASSUME_NONNULL_END
