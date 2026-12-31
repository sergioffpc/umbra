// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks two properties of a LazyFormat:
//
// - It gives the same message as std::format.
// - It puts nothing together until Format is called. This is why LazyFormat
//   exists: a call that succeeds must not pay for the message of an error
//   that it never returns. An argument that counts how often it is formatted
//   shows it.

#include "umbra/base/core/lazy_format.h"

#include <gtest/gtest.h>

#include <format>
#include <string>
#include <string_view>

namespace umbra::base::core {
namespace {

// A value that counts the times it is formatted into `formats`.
struct Counted {
  // The count, incremented by every format. The test owns it.
  int* formats;
};

}  // namespace
}  // namespace umbra::base::core

// Formats a Counted as "counted", and counts it.
template <>
struct std::formatter<umbra::base::core::Counted>
    : std::formatter<std::string_view> {
  // Writes "counted" into the context's output, and counts the call.
  std::format_context::iterator format(
      const umbra::base::core::Counted& counted,
      std::format_context& context) const {
    ++*counted.formats;
    return std::formatter<std::string_view>::format("counted", context);
  }
};

namespace umbra::base::core {
namespace {

// The message `message` makes, as a call that fails formats it.
std::string Formatted(const LazyFormat& message) { return message.Format(); }

// Leaves `message` unformatted, as a call that succeeds does.
void Unformatted(const LazyFormat& /*message*/) {}

// A LazyFormat makes the message std::format would. "cannot {} device {}"
// with "use" and 3 gives "cannot use device 3".
TEST(LazyFormatTest, FormatsItsArgumentsWhenAsked) {
  const std::string_view verb = "use";
  const int ordinal = 3;
  EXPECT_EQ(Formatted(LazyFormat("cannot {} device {}",
                                 std::make_format_args(verb, ordinal))),
            "cannot use device 3");
}

// A format string without arguments formats to itself.
TEST(LazyFormatTest, FormatsAStringWithoutArguments) {
  EXPECT_EQ(
      Formatted(LazyFormat("cannot create a stream", std::make_format_args())),
      "cannot create a stream");
}

// A LazyFormat formats nothing until Format is called. The formatter of an
// argument never runs while the message stays unformatted. It runs once
// when the message is formatted.
TEST(LazyFormatTest, FormatsNothingUntilAsked) {
  int formats = 0;
  const Counted counted{.formats = &formats};
  Unformatted(LazyFormat("{}", std::make_format_args(counted)));
  EXPECT_EQ(formats, 0);
  EXPECT_EQ(Formatted(LazyFormat("{}", std::make_format_args(counted))),
            "counted");
  EXPECT_EQ(formats, 1);
}

}  // namespace
}  // namespace umbra::base::core
