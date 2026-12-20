// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how include/umbra/base/quantity/quantity_format.h writes values for a
// person, on values worked by hand:
//
// - a quantity scaled by the prefixes or divisions of its unit, with three
//   significant digits;
// - a quantity in the unit the format fixes;
// - a fraction as a percentage, with the decimals and the width its format
//   fixes;
// - an index and a count as numbers.

#include "umbra/base/quantity/quantity_format.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <format>
#include <numbers>
#include <string_view>

#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::quantity {
namespace {

// A duration in seconds, scaled by the divisions of time.
struct Second {
  static constexpr UnitScaling kScaling = UnitScaling::kTime;
  static constexpr std::string_view kSymbol = "s";
};

// The index and count tag of the frames of a test.
struct Frame {
  using Rep = std::uint32_t;
};

using Length = Meters<double>;
using Seconds = Quantity<Second, double>;
using Temperature = Kelvins<float>;

// A length takes the SI prefix that gives a number in [1, 1000). 0.001 m
// is "1 mm", and a negative length keeps its sign.
TEST(QuantityFormatTest, ScalesBySiPrefixes) {
  EXPECT_EQ(std::format("{}", Length(0.001)), "1 mm");
  EXPECT_EQ(std::format("{}", Length(10000.0)), "10 km");
  EXPECT_EQ(std::format("{}", Length(1.0)), "1 m");
  EXPECT_EQ(std::format("{}", Length(0.0)), "0 m");
  EXPECT_EQ(std::format("{}", Length(-2.5e-6)), "-2.5 µm");
}

// A number keeps three significant digits: 1.23456 m is "1.23 m".
TEST(QuantityFormatTest, KeepsThreeSignificantDigits) {
  EXPECT_EQ(std::format("{}", Length(1.23456)), "1.23 m");
  EXPECT_EQ(std::format("{}", Length(123.456)), "123 m");
  // A number that rounds up to a thousand takes the next prefix.
  EXPECT_EQ(std::format("{}", Length(999.7)), "1 km");
}

// A size takes the binary prefix that gives a number in [1, 1024). 1536
// bytes is "1.5 KiB".
TEST(QuantityFormatTest, ScalesBytesByBinaryPrefixes) {
  EXPECT_EQ(std::format("{}", Bytes(1536)), "1.5 KiB");
  EXPECT_EQ(std::format("{}", Bytes(900)), "900 B");
  EXPECT_EQ(std::format("{}", kGiB * 3U), "3 GiB");
  // A whole number keeps every digit, beyond the three significant ones.
  EXPECT_EQ(std::format("{}", Bytes(1023)), "1023 B");
}

// A duration takes the divisions of time: 90 s is "1 min 30 s", 0.25 s is
// "250 ms", and 7500 s is "2 h 5 min".
TEST(QuantityFormatTest, ScalesDurationsByTheDivisionsOfTime) {
  EXPECT_EQ(std::format("{}", Seconds(90.0)), "1 min 30 s");
  EXPECT_EQ(std::format("{}", Seconds(0.25)), "250 ms");
  EXPECT_EQ(std::format("{}", Seconds(2.5e-8)), "25 ns");
  EXPECT_EQ(std::format("{}", Seconds(2.346)), "2.35 s");
  EXPECT_EQ(std::format("{}", Seconds(7500.0)), "2 h 5 min");
}

// A duration of a minute or more is whole minutes and seconds, "1 min 12 s",
// and from an hour whole hours and minutes, "2 h 5 min". 3599.6 s rounds
// to a whole hour. A negative duration keeps its sign.
TEST(QuantityFormatTest, WritesMinutesAndHours) {
  using std::chrono::duration;
  EXPECT_EQ(FormatMinutesAndHours(duration<double>(72.4)), "1 min 12 s");
  EXPECT_EQ(FormatMinutesAndHours(std::chrono::minutes(1)), "1 min 0 s");
  EXPECT_EQ(FormatMinutesAndHours(duration<double>(3599.6)), "1 h 0 min");
  EXPECT_EQ(FormatMinutesAndHours(duration<double>(7500.0)), "2 h 5 min");
  EXPECT_EQ(FormatMinutesAndHours(duration<double>(-90.0)), "-1 min 30 s");
}

// A fixed unit takes no prefix: 6500 K stays "6500 K", not "6.5 kK".
TEST(QuantityFormatTest, LeavesAFixedUnitUnscaled) {
  EXPECT_EQ(std::format("{}", Temperature(6500.0F)), "6500 K");
  EXPECT_EQ(std::format("{}", Temperature(0.5F)), "0.5 K");
}

// The units of light are written with their symbols. A luminance and an
// intensity take SI prefixes: 1600 cd/m² is "1.6 kcd/m²". A temperature, a
// wavelength and an exposure take none: 2 stops are "2 EV". A format may fix
// cd/m² as the unit, and whole nits then keep every digit.
TEST(QuantityFormatTest, WritesTheUnitsOfLight) {
  EXPECT_EQ(std::format("{}", Nits<float>(1600.0F)), "1.6 kcd/m²");
  EXPECT_EQ(std::format("{:cd/m²}", Nits<std::uint16_t>(1234)), "1234 cd/m²");
  EXPECT_EQ(std::format("{:cd/m²}", Nits<std::uint16_t>()), "0 cd/m²");
  EXPECT_EQ(std::format("{}", Nits<float>(100.0F)), "100 cd/m²");
  EXPECT_EQ(std::format("{}", Candelas<float>(0.25F)), "250 mcd");
  EXPECT_EQ(std::format("{}", Kelvins<float>(2700.0F)), "2700 K");
  EXPECT_EQ(std::format("{}", Nanometers<float>(555.0F)), "555 nm");
  EXPECT_EQ(std::format("{}", Stops<float>(2.0F)), "2 EV");
  EXPECT_EQ(std::format("{}", Stops<float>(-0.5F)), "-0.5 EV");
}

// An angle is written in degrees, whichever unit holds it. π/2 radians is
// "90°", and a format may fix the degree as the unit.
TEST(QuantityFormatTest, WritesAnglesInDegrees) {
  EXPECT_EQ(std::format("{}", Degrees<double>(0.53)), "0.53°");
  EXPECT_EQ(std::format("{}", Radians<double>(0.5 * std::numbers::pi)), "90°");
  EXPECT_EQ(std::format("{:°}", Radians<float>(std::numbers::pi_v<float>)),
            "180°");
}

// A format may fix the unit, and the value is written in it unscaled. A
// MiB in "{:KiB}" is "1024 KiB", and 90 s in "{:min}" is "1.5 min".
TEST(QuantityFormatTest, WritesInTheUnitTheFormatFixes) {
  EXPECT_EQ(std::format("{:KiB}", kMiB), "1024 KiB");
  EXPECT_EQ(std::format("{:m}", Length(10000.0)), "10000 m");
  EXPECT_EQ(std::format("{:mm}", Length(0.25)), "250 mm");
  EXPECT_EQ(std::format("{:ms}", Seconds(90.0)), "90000 ms");
  EXPECT_EQ(std::format("{:min}", Seconds(90.0)), "1.5 min");
  EXPECT_EQ(std::format("{:K}", Temperature(6500.0F)), "6500 K");
}

// A fraction is written as a percentage, with three significant digits and
// no space before the sign: 0.125 is "12.5%", and 1 is "100%".
TEST(QuantityFormatTest, WritesAFractionAsAPercentage) {
  EXPECT_EQ(std::format("{}", Fraction(0.125F)), "12.5%");
  EXPECT_EQ(std::format("{}", Fraction(1.0F)), "100%");
  EXPECT_EQ(std::format("{}", Fraction()), "0%");
  EXPECT_EQ(std::format("{}", Fraction(0.01234F)), "1.23%");
}

// A format fixes the decimals of a percentage. With none, 0.154 is "15%",
// and a half rounds away from zero: 0.125 is "13%".
TEST(QuantityFormatTest, WritesAPercentageWithNoDecimals) {
  EXPECT_EQ(std::format("{:.0}", Fraction(0.154F)), "15%");
  EXPECT_EQ(std::format("{:.0}", Fraction(0.125F)), "13%");
  EXPECT_EQ(std::format("{:.0}", Fraction(1.0F)), "100%");
  EXPECT_EQ(std::format("{:.0}", Fraction()), "0%");
}

// A half rounds up whatever the fraction's float makes of it. 7 of 40 is
// 17.5%, held as a little less, and 1 of 200 is 0.5%. They are "18%" and
// "1%". 25 of 2000 is 1.25%, "1.3%" with one decimal.
TEST(QuantityFormatTest, RoundsAHalfUpDespiteTheFloat) {
  EXPECT_EQ(std::format("{:.0}", ShareOf(7, 40)), "18%");
  EXPECT_EQ(std::format("{:.0}", ShareOf(1, 200)), "1%");
  EXPECT_EQ(std::format("{:.1}", ShareOf(25, 2000)), "1.3%");
}

// With one decimal fixed, 0.018 is "1.8%", and the decimal stays when it
// is a zero: 0.02 is "2.0%".
TEST(QuantityFormatTest, WritesAPercentageWithOneDecimal) {
  EXPECT_EQ(std::format("{:.1}", Fraction(0.018F)), "1.8%");
  EXPECT_EQ(std::format("{:.1}", Fraction(0.02F)), "2.0%");
  EXPECT_EQ(std::format("{:.1}", Fraction(0.12345F)), "12.3%");
}

// A format fixes the width of a percentage too, for a column that aligns.
// The width counts the sign, and the text is aligned to the right: 0.05 in
// four columns is "  5%". A text wider than the width is written whole.
TEST(QuantityFormatTest, WritesAPercentageInAWidth) {
  EXPECT_EQ(std::format("{:4.0}", Fraction(0.05F)), "  5%");
  EXPECT_EQ(std::format("{:4.0}", Fraction(0.5F)), " 50%");
  EXPECT_EQ(std::format("{:4.0}", Fraction(1.0F)), "100%");
  EXPECT_EQ(std::format("{:6}", Fraction(0.125F)), " 12.5%");
  EXPECT_EQ(std::format("{:2.1}", Fraction(0.125F)), "12.5%");
}

// An index and a count are written as their numbers, with the options of
// an integer: a count of 7 right-aligned in 4 columns is "   7".
TEST(QuantityFormatTest, WritesIndicesAndCountsAsNumbers) {
  EXPECT_EQ(std::format("{}", Index<Frame>(42)), "42");
  EXPECT_EQ(std::format("{:>4}", Count<Frame>(7)), "   7");
}

}  // namespace
}  // namespace umbra::base::quantity
