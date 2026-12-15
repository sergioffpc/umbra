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
#include <string_view>
#include <type_traits>

namespace umbra::core {
namespace {

// A length, the unit the tests scale by SI prefixes.
struct Meter {
  static constexpr UnitScaling kScaling = UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "m";
};

// A temperature, a unit that takes no prefix.
struct Kelvin {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "K";
};

using Meters = Quantity<Meter, float>;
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
static_assert(Addable<Meters, Meters>);
static_assert(!Addable<Meters, Temperature>);
static_assert(!Subtractable<Meters, Temperature>);
static_assert(!Orderable<Meters, Temperature>);
static_assert(!Addable<Meters, Quantity<Meter, double>>);

// A raw number is no quantity: it neither adds to one nor converts to one.
static_assert(!Addable<Meters, float>);
static_assert(!std::is_convertible_v<float, Meters>);
static_assert(!std::is_convertible_v<Meters, float>);

// A quantity scales by a number, and not by a quantity: meters times meters
// is no area.
static_assert(Multipliable<Meters, float>);
static_assert(Multipliable<float, Meters>);
static_assert(!Multipliable<Meters, Meters>);
static_assert(!Divisible<Meters, Temperature>);
static_assert(std::is_same_v<decltype(Meters(1.0F) / Meters(2.0F)), float>);

// A quantity is laid out as its number, so that a GPU reads it as the host
// wrote it.
static_assert(sizeof(Meters) == sizeof(float));
static_assert(std::is_trivially_copyable_v<Meters>);
static_assert(sizeof(Bytes) == sizeof(std::uint64_t));

TEST(QuantityTest, AddsAndSubtractsInItsUnit) {
  EXPECT_EQ((Meters(1.5F) + Meters(2.0F)).Value(), 3.5F);
  EXPECT_EQ((Meters(1.5F) - Meters(2.0F)).Value(), -0.5F);
  EXPECT_EQ((-Meters(1.5F)).Value(), -1.5F);
  Meters total(1.0F);
  total += Meters(2.0F);
  total -= Meters(0.5F);
  EXPECT_EQ(total, Meters(2.5F));
}

TEST(QuantityTest, ScalesByANumber) {
  EXPECT_EQ(Meters(1.5F) * 2.0F, Meters(3.0F));
  EXPECT_EQ(2.0F * Meters(1.5F), Meters(3.0F));
  EXPECT_EQ(Meters(3.0F) / 2.0F, Meters(1.5F));
}

TEST(QuantityTest, DividesByItsUnitIntoANumber) {
  EXPECT_EQ(Meters(3.0F) / Meters(1.5F), 2.0F);
}

TEST(QuantityTest, Compares) {
  EXPECT_LT(Meters(1.0F), Meters(2.0F));
  EXPECT_GE(Meters(2.0F), Meters(2.0F));
  EXPECT_NE(Meters(1.0F), Meters(2.0F));
}

TEST(QuantityTest, NamesTheBinaryMultiples) {
  EXPECT_EQ(kKiB.Value(), 1024U);
  EXPECT_EQ(kMiB / kKiB, 1024U);
  EXPECT_EQ(kGiB / kMiB, 1024U);
}

}  // namespace
}  // namespace umbra::core
