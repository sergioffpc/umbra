// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A quantity: a number typed by its unit, so that two numbers of different
// units do not mix unseen (docs/adr/0069-quantities-carry-their-unit.md).
// This file owns what a unit is, as include/umbra/math/spaces.h owns what a
// coordinate space is.
//
// A raw number says nothing of what it is. A light's size in meters and a
// cone's angle in degrees are both a float; a buffer's size in bytes and
// its count of elements are both an integer. Added, compared or passed in
// each other's place, they compile, and the image or the log comes out
// plausibly wrong. A Quantity<Unit, Rep> holds one number, of type Rep, and
// names its unit in its type, as an empty tag: it costs nothing at run time
// and exists only for the compiler. So
//
//   Quantity<Meter, float> size(0.5F);
//   size + size                     // a quantity in meters: 1 m
//   size * 2.0F                     // scaled by a number: 1 m
//   size / Quantity<Meter, float>(0.25F)   // a ratio, a number: 2
//   size + Quantity<Kelvin, float>(6500.0F)   // does not compile
//   size * size                     // does not compile
//
// The last is deliberate: there is no dimensional analysis. Meters times
// meters is no area by itself; a product that means something in a
// renderer is a named function where it is written, as a change of unit
// is (ToRadians, ToDegrees). A quantity of one Rep and the same quantity of
// another do not mix either: a change of precision is a conversion too.
//
// A raw number stands only at a boundary: a call into a dependency, the
// encoders of the wire and the files. There a quantity is made from its
// number by the explicit constructor, and its number is read by Value(), in
// one named place, which is where a reader looks for the unit:
//
//   // The size a GPU allocation takes, in bytes as CUDA counts them.
//   cudaMalloc(&data, size.Value());
//
// A Quantity is single-source (include/umbra/core/single_source.h): it is
// laid out as its Rep, so that a GPU reads it as the host wrote it, and
// nvcc compiles it as clang does. How a quantity is written for a person,
// with its unit and scaled, is include/umbra/core/quantity_format.h's.

#pragma once

#include <compare>
#include <concepts>
#include <cstdint>
#include <string_view>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// How a unit is scaled for a person to read
// (include/umbra/core/quantity_format.h): the prefixes or divisions it
// takes as its value grows or shrinks.
enum class UnitScaling : std::uint8_t {
  // SI prefixes, a step of 1000: millimeters, meters, kilometers.
  kSi,
  // Binary prefixes, a step of 1024: bytes, KiB, MiB, GiB.
  kBinary,
  // The divisions of time, from seconds: ns, µs, ms, s, then minutes and
  // hours.
  kTime,
  // No prefix at all: kelvin, nanometers, stops.
  kFixed,
};

// A unit: an empty tag that declares its symbol, as a person reads it
// after the number, and how it scales.
template <typename Tag>
concept Unit = std::is_empty_v<Tag> && requires {
  { Tag::kScaling } -> std::convertible_to<UnitScaling>;
  { Tag::kSymbol } -> std::convertible_to<std::string_view>;
};

// A number of type `Rep` in the unit `U`. Quantities of one unit and one
// Rep add, subtract and compare; a quantity scales by a number without
// unit; dividing two of one unit gives a number without unit. A default
// quantity is zero.
template <Unit U, typename Rep>
  requires std::is_arithmetic_v<Rep>
class Quantity {
 public:
  // The unit this quantity is in.
  using UnitType = U;
  // The number it holds.
  using RepType = Rep;

  constexpr Quantity() = default;

  // The quantity of `value` units: a raw number at a boundary becomes a
  // quantity here, and nowhere implicitly.
  UMBRA_HOST_DEVICE constexpr explicit Quantity(Rep value) : value_(value) {
    // Laid out as its number, so that a GPU reads it as the host wrote it.
    static_assert(sizeof(Quantity) == sizeof(Rep));
    static_assert(std::is_trivially_copyable_v<Quantity>);
  }

  // The raw number, in the unit `U`, for a boundary to hand over.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Rep Value() const { return value_; }

  // Adds `other`, of this unit.
  UMBRA_HOST_DEVICE constexpr Quantity& operator+=(Quantity other) {
    value_ = static_cast<Rep>(value_ + other.value_);
    return *this;
  }

  // Takes away `other`, of this unit.
  UMBRA_HOST_DEVICE constexpr Quantity& operator-=(Quantity other) {
    value_ = static_cast<Rep>(value_ - other.value_);
    return *this;
  }

  // The sum of two quantities of one unit.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Quantity operator+(
      Quantity lhs, Quantity rhs) {
    return lhs += rhs;
  }

  // The difference of two quantities of one unit.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Quantity operator-(
      Quantity lhs, Quantity rhs) {
    return lhs -= rhs;
  }

  // The opposite quantity, of a signed number only: a size in bytes has
  // none.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Quantity operator-(
      Quantity quantity)
    requires std::is_signed_v<Rep>
  {
    return Quantity(static_cast<Rep>(-quantity.value_));
  }

  // The quantity `factor` times larger.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Quantity operator*(
      Quantity quantity, Rep factor) {
    return Quantity(static_cast<Rep>(quantity.value_ * factor));
  }

  // See operator*(Quantity, Rep).
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Quantity operator*(
      Rep factor, Quantity quantity) {
    return quantity * factor;
  }

  // The quantity `divisor` times smaller.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Quantity operator/(
      Quantity quantity, Rep divisor) {
    return Quantity(static_cast<Rep>(quantity.value_ / divisor));
  }

  // How many times `divisor` goes into `quantity`: a ratio, without unit.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Rep operator/(
      Quantity quantity, Quantity divisor) {
    return static_cast<Rep>(quantity.value_ / divisor.value_);
  }

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Quantity lhs, Quantity rhs) = default;

  // Ordered as their numbers are; a NaN is unordered, as a float's is.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Quantity lhs, Quantity rhs) = default;

 private:
  // The number, in the unit `U`.
  Rep value_{};
};

// Bytes, the unit of every size in memory, on disk or on the wire. It
// scales by binary prefixes, as memory is laid out.
struct Byte {
  static constexpr UnitScaling kScaling = UnitScaling::kBinary;
  static constexpr std::string_view kSymbol = "B";
};

// A size in bytes, over 64 bits: a size of the host's memory may pass 4 GiB.
using Bytes = Quantity<Byte, std::uint64_t>;

// The binary multiples of a byte, named once here.
inline constexpr Bytes kKiB(std::uint64_t{1} << 10U);
inline constexpr Bytes kMiB(std::uint64_t{1} << 20U);
inline constexpr Bytes kGiB(std::uint64_t{1} << 30U);

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END
