// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how include/umbra/core/quantity_format.h writes quantities for a
// person, on values worked by hand: scaled by the prefixes or divisions of
// their unit, with three significant digits, or in the unit the format
// fixes; a fraction as a percentage; an index and a count as numbers.

#include "umbra/core/quantity_format.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <numbers>
#include <string_view>

#include "umbra/core/fraction.h"
#include "umbra/core/index.h"
#include "umbra/core/quantity.h"

namespace umbra::core {
namespace {

// A duration, in seconds, scaled by the divisions of time.
struct Second {
  static constexpr UnitScaling kScaling = UnitScaling::kTime;
  static constexpr std::string_view kSymbol = "s";
};

// A temperature, which takes no prefix.
struct Kelvin {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "K";
};

// The frames of a test.
struct Frame {
  using Rep = std::uint32_t;
};

using Length = Meters<double>;
using Seconds = Quantity<Second, double>;
using Temperature = Quantity<Kelvin, float>;

TEST(QuantityFormatTest, ScalesBySiPrefixes) {
  EXPECT_EQ(std::format("{}", Length(0.001)), "1 mm");
  EXPECT_EQ(std::format("{}", Length(10000.0)), "10 km");
  EXPECT_EQ(std::format("{}", Length(1.0)), "1 m");
  EXPECT_EQ(std::format("{}", Length(0.0)), "0 m");
  EXPECT_EQ(std::format("{}", Length(-2.5e-6)), "-2.5 µm");
}

TEST(QuantityFormatTest, KeepsThreeSignificantDigits) {
  EXPECT_EQ(std::format("{}", Length(1.23456)), "1.23 m");
  EXPECT_EQ(std::format("{}", Length(123.456)), "123 m");
  // Rounded up to a thousand, it takes the next prefix.
  EXPECT_EQ(std::format("{}", Length(999.7)), "1 km");
}

TEST(QuantityFormatTest, ScalesBytesByBinaryPrefixes) {
  EXPECT_EQ(std::format("{}", Bytes(1536)), "1.5 KiB");
  EXPECT_EQ(std::format("{}", Bytes(900)), "900 B");
  EXPECT_EQ(std::format("{}", kGiB * 3U), "3 GiB");
  // Every digit of a whole number is kept, past the three significant.
  EXPECT_EQ(std::format("{}", Bytes(1023)), "1023 B");
}

TEST(QuantityFormatTest, ScalesDurationsByTheDivisionsOfTime) {
  EXPECT_EQ(std::format("{}", Seconds(90.0)), "1 min 30 s");
  EXPECT_EQ(std::format("{}", Seconds(0.25)), "250 ms");
  EXPECT_EQ(std::format("{}", Seconds(2.5e-8)), "25 ns");
  EXPECT_EQ(std::format("{}", Seconds(2.346)), "2.35 s");
  EXPECT_EQ(std::format("{}", Seconds(7500.0)), "2 h 5 min");
}

TEST(QuantityFormatTest, LeavesAFixedUnitUnscaled) {
  EXPECT_EQ(std::format("{}", Temperature(6500.0F)), "6500 K");
  EXPECT_EQ(std::format("{}", Temperature(0.5F)), "0.5 K");
}

// An angle is read in degrees, whichever unit holds it.
TEST(QuantityFormatTest, WritesAnglesInDegrees) {
  EXPECT_EQ(std::format("{}", Degrees<double>(0.53)), "0.53°");
  EXPECT_EQ(std::format("{}", Radians<double>(0.5 * std::numbers::pi)), "90°");
  EXPECT_EQ(std::format("{:°}", Radians<float>(std::numbers::pi_v<float>)),
            "180°");
}

TEST(QuantityFormatTest, WritesInTheUnitTheFormatFixes) {
  EXPECT_EQ(std::format("{:KiB}", kMiB), "1024 KiB");
  EXPECT_EQ(std::format("{:m}", Length(10000.0)), "10000 m");
  EXPECT_EQ(std::format("{:mm}", Length(0.25)), "250 mm");
  EXPECT_EQ(std::format("{:ms}", Seconds(90.0)), "90000 ms");
  EXPECT_EQ(std::format("{:min}", Seconds(90.0)), "1.5 min");
  EXPECT_EQ(std::format("{:K}", Temperature(6500.0F)), "6500 K");
}

TEST(QuantityFormatTest, WritesAFractionAsAPercentage) {
  EXPECT_EQ(std::format("{}", Fraction(0.125F)), "12.5 %");
  EXPECT_EQ(std::format("{}", Fraction(1.0F)), "100 %");
  EXPECT_EQ(std::format("{}", Fraction()), "0 %");
}

TEST(QuantityFormatTest, WritesIndicesAndCountsAsNumbers) {
  EXPECT_EQ(std::format("{}", Index<Frame>(42)), "42");
  EXPECT_EQ(std::format("{:>4}", Count<Frame>(7)), "   7");
}

}  // namespace
}  // namespace umbra::core
