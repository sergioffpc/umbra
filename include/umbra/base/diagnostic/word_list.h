// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A list of words in a message, as a sentence writes it: "color", "albedo and
// normal", "color, albedo and normal". A comma stands between the words, and
// "and" before the last, with no comma before it. The code that writes a
// message knows the words, and learns how many there are only as it runs.

#pragma once

#include <span>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::diagnostic {

// `words` as a sentence lists them. Empty for no words.
[[nodiscard]] std::string WordList(std::span<const std::string_view> words);

// `words` as a sentence lists them, as above.
[[nodiscard]] std::string WordList(std::span<const std::string> words);

}  // namespace umbra::base::diagnostic

UMBRA_ASSUME_NONNULL_END
