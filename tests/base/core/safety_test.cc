// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the assertions of include/umbra/base/core/safety.h.
//
// An assertion is worth having only if two things are true, and the tests
// check both:
//
// - When its condition is false, the program ends at once, and says which
//   condition it was and where. A broken contract also says whose mistake it
//   is: the caller's, for a precondition, or the function's, for a
//   postcondition. These tests let the program end in a process of its own,
//   and read what it wrote.
// - When its condition is true, the program goes on as if the assertion were
//   not there. In a Release build, the debug assertion and the contracts do
//   not even compute their condition. A condition that counts how often it is
//   computed shows that.

#include "umbra/base/core/safety.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace umbra::base::core {
namespace {

// A choice with two values, for the exhaustive switch below.
enum class Side : std::uint8_t { kLeft, kRight };

// Gives the name of `side`, by an exhaustive switch whose end is
// unreachable.
const char* NameOf(Side side) {
  switch (side) {
    case Side::kLeft:
      return "left";
    case Side::kRight:
      return "right";
  }
  UMBRA_UNREACHABLE("a Side is one of its enumerators");
}

// Gives half of `even`, and asserts that `even` is even. The debug
// assertion stands in a nonblocking function, as one on the hot path does.
// It must compile with clang's function effect analysis on.
int Halved(int even) [[clang::nonblocking]] {
  UMBRA_DEBUG_ASSERT(even % 2 == 0, "only even numbers are halved");
  return even / 2;
}

// Says whether RootOf takes the right root, or a wrong one as a bug in
// RootOf would give.
enum class Solver : std::uint8_t { kRight, kWrong };

// Gives the whole number whose square is `square`, up to 100, by `solver`.
// It states its contract. It is constexpr, as many functions of the
// rendering code are. It is nonblocking, as those of the hot path are.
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

// A debug assertion stands in a nonblocking function: Halved(6) gives 3.
TEST(SafetyTest, ADebugAssertStandsInANonblockingFunction) {
  EXPECT_EQ(Halved(6), 3);
}

// A contract that holds lets the function return: the root of 64 is 8.
TEST(SafetyTest, AContractThatHoldsCarriesOn) {
  EXPECT_EQ(RootOf(64, Solver::kRight), 8);
}

// An assertion that holds evaluates its condition once, and carries on.
// The condition increments a counter, which ends at 1.
TEST(SafetyTest, AnAssertThatHoldsCarriesOn) {
  int checked = 0;
  UMBRA_ASSERT(++checked == 1, "the condition is evaluated once");
  EXPECT_EQ(checked, 1);
}

// A broken assertion aborts with its reason, its condition and its line.
// The case asserts 3 passes equal 4.
TEST(SafetyDeathTest, ABrokenAssertAbortsWithItsMessageAndLine) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const int passes = 3;
  EXPECT_DEATH(UMBRA_ASSERT(passes == 4, "the passes of a film add up"),
               "fatal: invariant broken: the passes of a film add up "
               "\\(passes == 4\\), at .*safety_test\\.cc:[0-9]+");
}

// An unreachable end aborts with its reason. The case first names a valid
// Side, then casts 7 to a Side, which no enumerator holds.
TEST(SafetyDeathTest, AnUnreachableAbortsWithItsMessage) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_STREQ(NameOf(Side::kRight), "right");
  EXPECT_DEATH(static_cast<void>(NameOf(static_cast<Side>(7))),
               "fatal: unreachable: a Side is one of its enumerators, at "
               ".*safety_test\\.cc:[0-9]+");
}

#ifdef NDEBUG

// Release never evaluates a debug assertion's condition. The condition
// increments a counter, which stays at 0.
TEST(SafetyTest, ADebugAssertIsCompiledOutOfRelease) {
  int evaluated = 0;
  UMBRA_DEBUG_ASSERT(++evaluated == 0, "never evaluated in Release");
  EXPECT_EQ(evaluated, 0);
}

// Release never evaluates a contract's conditions. Both counters stay at 0,
// and the wrong solver returns 9 for 64 without an abort.
TEST(SafetyTest, AContractIsCompiledOutOfRelease) {
  int evaluated = 0;
  UMBRA_EXPECTS(++evaluated == 0, "never evaluated in Release");
  UMBRA_ENSURES(++evaluated == 0, "never evaluated in Release");
  EXPECT_EQ(evaluated, 0);
  EXPECT_EQ(RootOf(64, Solver::kWrong), 9);
}

#else

// Outside Release, a broken debug assertion aborts as UMBRA_ASSERT does.
// The case asserts a depth of 9 is under 8.
TEST(SafetyDeathTest, ABrokenDebugAssertAbortsOutsideRelease) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const int depth = 9;
  EXPECT_DEATH(UMBRA_DEBUG_ASSERT(depth < 8, "a path is at most 8 deep"),
               "fatal: invariant broken: a path is at most 8 deep "
               "\\(depth < 8\\), at .*safety_test\\.cc:[0-9]+");
}

// A broken contract says which side broke it. A negative square breaks the
// precondition. The wrong solver breaks the postcondition.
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
}  // namespace umbra::base::core
