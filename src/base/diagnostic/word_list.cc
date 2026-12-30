// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a list of words is written in a message. See
// include/umbra/base/diagnostic/word_list.h.

#include "umbra/base/diagnostic/word_list.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace umbra::base::diagnostic {
namespace {

// `words` as a sentence lists them, whatever the type of a word.
template <typename Word>
std::string Listed(std::span<const Word> words) {
  std::string text;
  std::size_t left = words.size();
  for (const Word& word : words) {
    --left;
    if (!text.empty()) {
      text += left == 0 ? " and " : ", ";
    }
    text += word;
  }
  return text;
}

}  // namespace

std::string WordList(std::span<const std::string_view> words) {
  return Listed(words);
}

std::string WordList(std::span<const std::string> words) {
  return Listed(words);
}

}  // namespace umbra::base::diagnostic
