// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of WordList. It is right when no word, one word, two words and more
// read as a sentence lists them, whether the words are views or strings.

#include "umbra/base/diagnostic/word_list.h"

#include <gtest/gtest.h>

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace umbra::base::diagnostic {
namespace {

TEST(WordListTest, IsEmptyForNoWord) {
  EXPECT_EQ(WordList(std::span<const std::string_view>()), "");
}

TEST(WordListTest, IsTheWordForOne) {
  const std::array<std::string_view, 1> words{"normal"};
  EXPECT_EQ(WordList(words), "normal");
}

TEST(WordListTest, PutsAndBetweenTwo) {
  const std::array<std::string_view, 2> words{"albedo", "normal"};
  EXPECT_EQ(WordList(words), "albedo and normal");
}

TEST(WordListTest, PutsCommasBeforeTheLastTwo) {
  const std::vector<std::string> words{"color", "albedo", "normal", "depth"};
  EXPECT_EQ(WordList(words), "color, albedo, normal and depth");
}

}  // namespace
}  // namespace umbra::base::diagnostic
