// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks at compile time that the algebra of include/umbra/core/quantity.h
// rejects what has no meaning: two units added, subtracted or compared, a
// quantity scaled by another quantity, and a raw number taken for a
// quantity without the explicit constructor. Each check asks whether an
// expression compiles, so that a forbidden operation that started to
// compile fails the build. It then checks at run time the operations that
// do compile, on values worked by hand.

#include "umbra/core/quantity.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <numbers>
#include <string_view>
#include <type_traits>

namespace umbra::core {
namespace {

// A temperature, a unit that takes no prefix.
struct Kelvin {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "K";
};

using Length = Meters<float>;
using Temperature = Quantity<Kelvin, float>;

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

// Whether `left / right` compiles, and what it gives.
template <typename Left, typename Right>
concept Divisible =
    requires(const Left& left, const Right& right) { left / right; };

// Two units do not mix.
static_assert(Addable<Length, Length>);
static_assert(!Addable<Length, Temperature>);
static_assert(!Subtractable<Length, Temperature>);
static_assert(!Orderable<Length, Temperature>);
static_assert(!Addable<Length, Meters<double>>);
// A wavelength is no length of a scene.
static_assert(!Addable<Nanometers<float>, Meters<float>>);

// Degrees and radians, both angles, do not mix: one converts to the other.
static_assert(!Addable<Radians<float>, Degrees<float>>);
static_assert(!std::is_convertible_v<Degrees<float>, Radians<float>>);
// A change of precision is explicit, and keeps the unit.
static_assert(std::is_constructible_v<Length, Meters<double>>);
static_assert(!std::is_convertible_v<Meters<double>, Length>);
static_assert(!std::is_constructible_v<Length, Radians<double>>);

// A raw number is no quantity: it neither adds to one nor converts to one.
static_assert(!Addable<Length, float>);
static_assert(!std::is_convertible_v<float, Length>);
static_assert(!std::is_convertible_v<Length, float>);

// A quantity scales by a number, and not by a quantity: meters times meters
// is no area.
static_assert(Multipliable<Length, float>);
static_assert(Multipliable<float, Length>);
static_assert(!Multipliable<Length, Length>);
static_assert(!Divisible<Length, Temperature>);
static_assert(std::is_same_v<decltype(Length(1.0F) / Length(2.0F)), float>);

// A quantity is laid out as its number, so that a GPU reads it as the host
// wrote it.
static_assert(sizeof(Length) == sizeof(float));
static_assert(std::is_trivially_copyable_v<Length>);
static_assert(sizeof(Bytes) == sizeof(std::uint64_t));

TEST(QuantityTest, AddsAndSubtractsInItsUnit) {
  EXPECT_EQ((Length(1.5F) + Length(2.0F)).Value(), 3.5F);
  EXPECT_EQ((Length(1.5F) - Length(2.0F)).Value(), -0.5F);
  EXPECT_EQ((-Length(1.5F)).Value(), -1.5F);
  Length total(1.0F);
  total += Length(2.0F);
  total -= Length(0.5F);
  EXPECT_EQ(total, Length(2.5F));
}

TEST(QuantityTest, ScalesByANumber) {
  EXPECT_EQ(Length(1.5F) * 2.0F, Length(3.0F));
  EXPECT_EQ(2.0F * Length(1.5F), Length(3.0F));
  EXPECT_EQ(Length(3.0F) / 2.0F, Length(1.5F));
}

TEST(QuantityTest, DividesByItsUnitIntoANumber) {
  EXPECT_EQ(Length(3.0F) / Length(1.5F), 2.0F);
}

TEST(QuantityTest, Compares) {
  EXPECT_LT(Length(1.0F), Length(2.0F));
  EXPECT_GE(Length(2.0F), Length(2.0F));
  EXPECT_NE(Length(1.0F), Length(2.0F));
}

// Half a turn is 180 degrees or π radians, exactly in either precision.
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

TEST(QuantityTest, NamesTheBinaryMultiples) {
  EXPECT_EQ(kKiB.Value(), 1024U);
  EXPECT_EQ(kMiB / kKiB, 1024U);
  EXPECT_EQ(kGiB / kMiB, 1024U);
}

}  // namespace
}  // namespace umbra::core
