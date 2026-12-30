// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks what a quantity can do (include/umbra/base/quantity/quantity.h). At
// compile time, the tests check that what has no meaning does not compile:
//
// - two units added, subtracted or compared;
// - a quantity multiplied by another quantity;
// - a raw number taken for a quantity without the explicit constructor.
//
// Each of these checks asks whether an expression compiles. A forbidden
// operation that compiles thus fails the build. At run time, the tests check
// the allowed operations on values worked by hand.

#include "umbra/base/quantity/quantity.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <numbers>
#include <type_traits>

namespace umbra::base::quantity {
namespace {

using Length = Meters<float>;
using Temperature = Kelvins<float>;

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// Whether `left - right` compiles.
template <typename Left, typename Right>
concept Subtractable =
    requires(const Left& left, const Right& right) { left - right; };

// Whether `left < right` compiles.
template <typename Left, typename Right>
concept Orderable =
    requires(const Left& left, const Right& right) { left < right; };

// Whether `left * right` compiles.
template <typename Left, typename Right>
concept Multipliable =
    requires(const Left& left, const Right& right) { left * right; };

// Whether `left / right` compiles.
template <typename Left, typename Right>
concept Divisible =
    requires(const Left& left, const Right& right) { left / right; };

// Two units do not mix, nor do two Reps of one unit.
static_assert(Addable<Length, Length>);
static_assert(!Addable<Length, Temperature>);
static_assert(!Subtractable<Length, Temperature>);
static_assert(!Orderable<Length, Temperature>);
static_assert(!Addable<Length, Meters<double>>);
// A wavelength is not a length of a scene.
static_assert(!Addable<Nanometers<float>, Meters<float>>);

// The units of light do not mix either. A luminance is not an intensity,
// and an exposure in stops is no factor until ToLinearScale makes it one.
static_assert(!Addable<Nits<float>, Candelas<float>>);
static_assert(!Multipliable<Nits<float>, Stops<float>>);
static_assert(!std::is_convertible_v<Stops<float>, float>);

// Degrees and radians, both angles, do not mix. Only ToRadians and
// ToDegrees convert one to the other.
static_assert(!Addable<Radians<float>, Degrees<float>>);
static_assert(!std::is_convertible_v<Degrees<float>, Radians<float>>);
// A change of precision is explicit, and keeps the unit. No conversion
// changes the unit.
static_assert(std::is_constructible_v<Length, Meters<double>>);
static_assert(!std::is_convertible_v<Meters<double>, Length>);
static_assert(!std::is_constructible_v<Length, Radians<double>>);

// A raw number is not a quantity. It neither adds to a quantity nor
// converts to or from one.
static_assert(!Addable<Length, float>);
static_assert(!std::is_convertible_v<float, Length>);
static_assert(!std::is_convertible_v<Length, float>);

// A quantity scales by a number, and not by a quantity: meters times meters
// is not an area. Two quantities of one unit divide into a number.
static_assert(Multipliable<Length, float>);
static_assert(Multipliable<float, Length>);
static_assert(!Multipliable<Length, Length>);
static_assert(!Divisible<Length, Temperature>);
static_assert(std::is_same_v<decltype(Length(1.0F) / Length(2.0F)), float>);

// A quantity is laid out as its number, so a GPU reads it as the host
// wrote it.
static_assert(sizeof(Length) == sizeof(float));
static_assert(std::is_trivially_copyable_v<Length>);
static_assert(sizeof(Bytes) == sizeof(std::uint64_t));

// Quantities of one unit add and subtract into that unit. Sums, a
// difference, a negation and the compound forms give the worked values.
TEST(QuantityTest, AddsAndSubtractsInItsUnit) {
  EXPECT_EQ((Length(1.5F) + Length(2.0F)).Value(), 3.5F);
  EXPECT_EQ((Length(1.5F) - Length(2.0F)).Value(), -0.5F);
  EXPECT_EQ((-Length(1.5F)).Value(), -1.5F);
  Length total(1.0F);
  total += Length(2.0F);
  total -= Length(0.5F);
  EXPECT_EQ(total, Length(2.5F));
}

// A quantity scales by a number from either side, and divides by one:
// 1.5 m times 2 is 3 m.
TEST(QuantityTest, ScalesByANumber) {
  EXPECT_EQ(Length(1.5F) * 2.0F, Length(3.0F));
  EXPECT_EQ(2.0F * Length(1.5F), Length(3.0F));
  EXPECT_EQ(Length(3.0F) / 2.0F, Length(1.5F));
}

// Two quantities of one unit divide into a plain number: 3 m over 1.5 m
// is 2.
TEST(QuantityTest, DividesByItsUnitIntoANumber) {
  EXPECT_EQ(Length(3.0F) / Length(1.5F), 2.0F);
}

// Quantities order and compare as their numbers do: 1 m is less than
// 2 m.
TEST(QuantityTest, Compares) {
  EXPECT_LT(Length(1.0F), Length(2.0F));
  EXPECT_GE(Length(2.0F), Length(2.0F));
  EXPECT_NE(Length(1.0F), Length(2.0F));
}

// ToRadians and ToDegrees convert exactly at a half turn. 180 degrees is
// π radians in float and in double. A quarter turn is 90 degrees.
TEST(QuantityTest, ConvertsBetweenDegreesAndRadians) {
  EXPECT_EQ(ToRadians(Degrees<float>(180.0F)),
            Radians<float>(std::numbers::pi_v<float>));
  EXPECT_EQ(ToRadians(Degrees<double>(180.0)),
            Radians<double>(std::numbers::pi));
  EXPECT_EQ(ToDegrees(Radians<float>(std::numbers::pi_v<float>)),
            Degrees<float>(180.0F));
  EXPECT_DOUBLE_EQ(ToDegrees(Radians<double>(0.5 * std::numbers::pi)).Value(),
                   90.0);
}

// Each stop doubles the light: 0 stops scale by 1, 3 stops by 8, and one
// stop less halves. A luminance of 2 cd/m² exposed 3 stops up is 16 cd/m².
TEST(QuantityTest, TurnsStopsIntoALinearScale) {
  EXPECT_EQ(ToLinearScale(Stops<float>(0.0F)), 1.0F);
  EXPECT_EQ(ToLinearScale(Stops<float>(3.0F)), 8.0F);
  EXPECT_EQ(ToLinearScale(Stops<double>(-1.0)), 0.5);
  EXPECT_EQ(Nits<float>(2.0F) * ToLinearScale(Stops<float>(3.0F)),
            Nits<float>(16.0F));
}

// The binary multiples of a byte step by 1024: a KiB is 1024 bytes, and
// each next multiple is 1024 of the one before.
TEST(QuantityTest, NamesTheBinaryMultiples) {
  EXPECT_EQ(kKiB.Value(), 1024U);
  EXPECT_EQ(kMiB / kKiB, 1024U);
  EXPECT_EQ(kGiB / kMiB, 1024U);
}

// A count of elements becomes bytes by its element's size: 3 floats take
// 12 bytes, and no element takes none.
TEST(QuantityTest, SizesACountOfElements) {
  EXPECT_EQ(BytesOf<float>(3), Bytes(12));
  EXPECT_EQ(BytesOf<std::uint64_t>(0), Bytes(0));
  EXPECT_EQ(BytesOf<char>(kKiB.Value()), kKiB);
}

}  // namespace
}  // namespace umbra::base::quantity
