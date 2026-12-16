// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the assertions of the safety header: an invariant that breaks
// ends the process at once, saying which and why, so that the crash report
// and these tests catch it, rather than letting the state it guards be
// corrupted silently. The debug variant, for the hot path, must cost a
// Release build nothing: its condition is not even evaluated there. So must
// the two that state a function's contract, whose line says which side broke
// it: its caller, a precondition, or the function, a postcondition.

#include "umbra/core/safety.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace umbra::core {
namespace {

// A choice with two values, for the exhaustive switch below.
enum class Side : std::uint8_t { kLeft, kRight };

// The name of `side`, by an exhaustive switch whose end is unreachable.
const char* NameOf(Side side) {
  switch (side) {
    case Side::kLeft:
      return "left";
    case Side::kRight:
      return "right";
  }
  UMBRA_UNREACHABLE("a Side is one of its enumerators");
}

// Half of `even`, asserted even: a debug assertion in a nonblocking
// function, as one on the hot path is, which must compile with clang's
// function effect analysis on.
int Halved(int even) [[clang::nonblocking]] {
  UMBRA_DEBUG_ASSERT(even % 2 == 0, "only even numbers are halved");
  return even / 2;
}

// Whether a root taken by RootOf is the right one or a wrong one, as a bug
// of its own would give.
enum class Solver : std::uint8_t { kRight, kWrong };

// The whole number whose square is `square`, up to 100, by `solver`, with its
// contract: constexpr, as many of the rendering code's functions are, and
// nonblocking, as those of the hot path are.
constexpr int RootOf(int square, Solver solver) [[clang::nonblocking]] {
  UMBRA_EXPECTS(square >= 0, "a square is never negative");
  int root = 0;
  while (root < 10 && root * root < square) {
    ++root;
  }
  if (solver == Solver::kWrong) {
    ++root;
  }
  UMBRA_ENSURES(root * root == square, "the search stops on the root");
  return root;
}

// A contract that holds stands in a constant expression.
static_assert(RootOf(49, Solver::kRight) == 7);

TEST(SafetyTest, ADebugAssertStandsInANonblockingFunction) {
  EXPECT_EQ(Halved(6), 3);
}

TEST(SafetyTest, AContractThatHoldsCarriesOn) {
  EXPECT_EQ(RootOf(64, Solver::kRight), 8);
}

TEST(SafetyTest, AnAssertThatHoldsCarriesOn) {
  int checked = 0;
  UMBRA_ASSERT(++checked == 1, "the condition is evaluated once");
  EXPECT_EQ(checked, 1);
}

TEST(SafetyDeathTest, ABrokenAssertAbortsWithItsMessageAndLine) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const int passes = 3;
  EXPECT_DEATH(UMBRA_ASSERT(passes == 4, "the passes of a film add up"),
               "fatal: invariant broken: the passes of a film add up "
               "\\(passes == 4\\), at .*safety_test\\.cc:[0-9]+");
}

TEST(SafetyDeathTest, AnUnreachableAbortsWithItsMessage) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_STREQ(NameOf(Side::kRight), "right");
  EXPECT_DEATH(static_cast<void>(NameOf(static_cast<Side>(7))),
               "fatal: unreachable: a Side is one of its enumerators, at "
               ".*safety_test\\.cc:[0-9]+");
}

#ifdef NDEBUG

TEST(SafetyTest, ADebugAssertIsCompiledOutOfRelease) {
  int evaluated = 0;
  UMBRA_DEBUG_ASSERT(++evaluated == 0, "never evaluated in Release");
  EXPECT_EQ(evaluated, 0);
}

TEST(SafetyTest, AContractIsCompiledOutOfRelease) {
  int evaluated = 0;
  UMBRA_EXPECTS(++evaluated == 0, "never evaluated in Release");
  UMBRA_ENSURES(++evaluated == 0, "never evaluated in Release");
  EXPECT_EQ(evaluated, 0);
  EXPECT_EQ(RootOf(64, Solver::kWrong), 9);
}

#else

TEST(SafetyDeathTest, ABrokenDebugAssertAbortsOutsideRelease) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const int depth = 9;
  EXPECT_DEATH(UMBRA_DEBUG_ASSERT(depth < 8, "a path is at most 8 deep"),
               "fatal: invariant broken: a path is at most 8 deep "
               "\\(depth < 8\\), at .*safety_test\\.cc:[0-9]+");
}

TEST(SafetyDeathTest, ABrokenContractSaysWhichSideBrokeIt) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(RootOf(-4, Solver::kRight)),
               "fatal: invariant broken: precondition: a square is never "
               "negative \\(square >= 0\\), at .*safety_test\\.cc:[0-9]+");
  EXPECT_DEATH(static_cast<void>(RootOf(64, Solver::kWrong)),
               "fatal: invariant broken: postcondition: the search stops on "
               "the root \\(root \\* root == square\\), at "
               ".*safety_test\\.cc:[0-9]+");
}

#endif

}  // namespace
}  // namespace umbra::core
