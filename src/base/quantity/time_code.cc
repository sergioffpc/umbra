// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the text of a time code is written. What the text is for is in
// include/umbra/base/quantity/time_code.h.
//
// A computer cannot hold most decimals exactly. The double closest to 0.1 is
// 0.1000000000000000055..., and a name with all those digits would be of no use
// to anyone. So DecimalText asks std::to_chars for the shortest decimal that
// reads back to the same double, which is "0.1". It asks for the fixed form,
// which has no exponent.
//
// Source:
// - ISO/IEC 14882, "Programming languages — C++", working draft,
//   https://eel.is/c++draft/charconv.to.chars; section [charconv.to.chars],
//   the shortest text that std::from_chars reads back to the same value.

#include "umbra/base/quantity/time_code.h"

#include <array>
#include <charconv>
#include <string>
#include <system_error>

namespace umbra::base::quantity {
namespace {

// The shortest decimal that reads back to `value`, without an exponent. -0
// gives 0.
std::string ShortestDecimal(double value) {
  // Room for the longest text, and more. The longest are numbers very close to
  // zero, which have hundreds of zeros after the point. They take up to 324
  // digits after it, so 327 characters with "-0." in front.
  std::array<char, 400> text{};
  const auto [end, error] =
      std::to_chars(text.begin(), text.end(), value == 0.0 ? 0.0 : value,
                    std::chars_format::fixed);
  return error == std::errc() ? std::string(text.begin(), end) : std::string();
}

}  // namespace

std::string DecimalText(TimeCode time_code) {
  return ShortestDecimal(time_code.Value());
}

std::string DecimalText(TimeCodeInterval interval) {
  return ShortestDecimal(interval.Value());
}

}  // namespace umbra::base::quantity
