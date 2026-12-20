// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A quantity is a number typed by its unit. Two numbers of different units
// cannot mix unseen (docs/adr/0069-quantities-carry-their-unit.md). This
// file owns what a unit is. include/umbra/base/math/spaces.h owns what a
// coordinate space is in the same way.
//
// A raw number does not say what it measures. A light's size in meters and
// a cone's angle in degrees are both a float. A buffer's size in bytes and
// its count of elements are both an integer. Code that adds, compares or
// swaps such numbers still compiles. The image or the log then comes out
// plausibly wrong.
//
// A Quantity<Unit, Rep> holds one number of type Rep. Its type names its
// unit as an empty tag. The tag costs nothing at run time and exists only
// for the compiler:
//
//   Quantity<Meter, float> size(0.5F);
//   size + size                     // a quantity in meters: 1 m
//   size * 2.0F                     // scaled by a number: 1 m
//   size / Quantity<Meter, float>(0.25F)   // a ratio, a number: 2
//   size + Quantity<Kelvin, float>(6500.0F)   // does not compile
//   size * size                     // does not compile
//
// The last line fails on purpose: umbra does no dimensional analysis.
// Meters times meters is not an area by itself. A product with a meaning
// in a renderer is a named function where it is written. A change of unit
// is a named function too: ToRadians and ToDegrees. So is the factor an
// exposure in stops stands for: ToLinearScale.
//
// A quantity of one Rep does not mix with the same quantity of another Rep
// either. A change of precision is an explicit conversion, as it is
// between the values of umbra::base::math.
//
// A raw number stands only at a boundary: a call into a dependency, or the
// encoders of the wire and the files. There the explicit constructor makes
// a quantity from its number. Value() reads the number back. That one named
// place is where a reader looks for the unit:
//
//   // The size a GPU allocation takes, in bytes as CUDA counts them.
//   cudaMalloc(&data, size.Value());
//
// A Quantity is single-source (include/umbra/base/core/single_source.h). It is
// laid out as its Rep, so a GPU reads it as the host wrote it. nvcc
// compiles it as clang does. include/umbra/base/quantity/quantity_format.h
// writes a quantity for a person, with its unit and scaled.

#pragma once

#include <cmath>
#include <compare>
#include <concepts>
#include <cstdint>
#include <numbers>
#include <string_view>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// How a unit scales for a person to read. It names the prefixes or
// divisions a value takes as it grows or shrinks
// (include/umbra/base/quantity/quantity_format.h).
enum class UnitScaling : std::uint8_t {
  // SI prefixes, a step of 1000: millimeters, meters, kilometers.
  kSi,
  // Binary prefixes, a step of 1024: bytes, KiB, MiB, GiB.
  kBinary,
  // The divisions of time, from seconds: ns, µs, ms and s, then minutes
  // and hours.
  kTime,
  // No prefix at all: degrees, kelvin, nanometers, stops.
  kFixed,
};

// A unit is an empty tag. It declares its symbol, which a person reads
// after the number, and how it scales.
template <typename Tag>
concept Unit = std::is_empty_v<Tag> && requires {
  { Tag::kScaling } -> std::convertible_to<UnitScaling>;
  { Tag::kSymbol } -> std::convertible_to<std::string_view>;
};

// A number of type `Rep` in the unit `U`. Quantities of one unit and one
// Rep add, subtract and compare. A quantity scales by a number without a
// unit. Two quantities of one unit divide into a number without a unit. A
// default quantity is zero.
template <Unit U, typename Rep>
  requires std::is_arithmetic_v<Rep>
class Quantity {
 public:
  // The unit this quantity is in.
  using UnitType = U;
  // The type of the number the quantity holds.
  using RepType = Rep;

  constexpr Quantity() = default;

  // The quantity of `value` units. A raw number at a boundary becomes a
  // quantity here, and never implicitly.
  UMBRA_HOST_DEVICE constexpr explicit Quantity(Rep value) : value_(value) {
    // A quantity is laid out as its number, so a GPU reads it as the host
    // wrote it.
    static_assert(sizeof(Quantity) == sizeof(Rep));
    static_assert(std::is_trivially_copyable_v<Quantity>);
  }

  // The quantity `other`, with its number converted to Rep. The number
  // rounds where Rep is narrower. The conversion is explicit, and keeps the
  // unit.
  template <typename Other>
    requires(!std::same_as<Other, Rep>)
  UMBRA_HOST_DEVICE constexpr explicit Quantity(const Quantity<U, Other>& other)
      : Quantity(static_cast<Rep>(other.Value())) {}

  // The raw number in the unit `U`, for a boundary to hand over.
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

  // The opposite quantity. Only a signed Rep has one: a size in bytes has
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

  // Two quantities of one unit are equal when their numbers are.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Quantity lhs, Quantity rhs) = default;

  // Quantities order as their numbers do. A NaN is unordered, as in a
  // float.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Quantity lhs, Quantity rhs) = default;

 private:
  // The number, in the unit `U`.
  Rep value_{};
};

// Bytes are the unit of every size in memory, on disk or on the wire. A
// byte scales by binary prefixes, as memory is laid out.
struct Byte {
  static constexpr UnitScaling kScaling = UnitScaling::kBinary;
  static constexpr std::string_view kSymbol = "B";
};

// A size in bytes, over 64 bits. A size of the host's memory may pass
// 4 GiB.
using Bytes = Quantity<Byte, std::uint64_t>;

// The binary multiples of a byte. This file names them once.
inline constexpr Bytes kKiB(std::uint64_t{1} << 10U);
inline constexpr Bytes kMiB(std::uint64_t{1} << 20U);
inline constexpr Bytes kGiB(std::uint64_t{1} << 30U);

// The bytes that `count` elements of type Element take, laid out one after
// another. A count of elements is not a size: it becomes one here, by the
// size of its element.
template <typename Element>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Bytes BytesOf(std::uint64_t count) {
  return Bytes(count * sizeof(Element));
}

// Meters are the unit of every length in render data. The render delegate
// converts a stage's own units into meters as it syncs
// (include/umbra/render/frontend/delegate/meters.h).
struct Meter {
  static constexpr UnitScaling kScaling = UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "m";
};

// A length in meters.
template <typename Rep>
using Meters = Quantity<Meter, Rep>;

// Nanometers are the unit of every wavelength of light
// (include/umbra/render/backend/spectrum/wavelengths.h). A nanometer is 10⁻⁹ m.
// It is a unit apart from Meter, since a wavelength is not a distance in a
// scene. The two never mix.
struct Nanometer {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "nm";
};

// A wavelength in nanometers.
template <typename Rep>
using Nanometers = Quantity<Nanometer, Rep>;

// Nits are the unit of luminance: how bright a surface looks from one
// direction. A nit is one candela per square meter, cd/m². UsdLux states a
// light's emission in nits
// (include/umbra/render/frontend/delegate/light.h).
struct Nit {
  static constexpr UnitScaling kScaling = UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "cd/m²";
};

// A luminance in nits.
template <typename Rep>
using Nits = Quantity<Nit, Rep>;

// Candelas are the unit of luminous intensity: the light a source sends
// into each unit of solid angle around one direction. An IES profile
// measures a lamp in candelas (include/umbra/contract/prim/light.h).
struct Candela {
  static constexpr UnitScaling kScaling = UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "cd";
};

// A luminous intensity in candelas.
template <typename Rep>
using Candelas = Quantity<Candela, Rep>;

// Kelvins are the unit of a color temperature: the temperature of the
// blackbody whose light tints a light's color
// (include/umbra/render/backend/spectrum/blackbody.h).
struct Kelvin {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "K";
};

// A temperature in kelvins.
template <typename Rep>
using Kelvins = Quantity<Kelvin, Rep>;

// Stops are the unit of an exposure. One stop more doubles the light, so
// an exposure is the power of 2 that scales it. A stop is no factor by
// itself: ToLinearScale gives the factor. A person reads an exposure in
// EV, the symbol photographers write a difference of exposure with.
struct Stop {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "EV";
};

// An exposure in stops.
template <typename Rep>
using Stops = Quantity<Stop, Rep>;

// The factor `exposure` scales light by: 2ᴱ for E stops. The factor is a
// number without unit, 1 at 0 stops. No other function turns stops into a
// factor.
template <std::floating_point Rep>
UMBRA_HOST_DEVICE [[nodiscard]] inline Rep ToLinearScale(Stops<Rep> exposure) {
  return std::exp2(exposure.Value());
}

// Radians are the unit of every angle in render data. The trigonometric
// functions take only radians (include/umbra/base/math/trigonometry.h). An
// angle in radians is the length of the arc it cuts from a circle of
// radius 1. A half turn is thus π. A person reads every angle in degrees,
// whatever unit holds it (include/umbra/base/quantity/quantity_format.h).
struct Radian {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "rad";
};

// An angle in radians. The name and documentation of what holds it say
// which angle it is, such as a diameter or a half-angle.
template <typename Rep>
using Radians = Quantity<Radian, Rep>;

// Degrees divide a half turn into 180. UsdLux and IES files author angles
// in degrees, and people read angles in them. Degrees stand only at those
// boundaries.
struct Degree {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "°";
};

// An angle in degrees.
template <typename Rep>
using Degrees = Quantity<Degree, Rep>;

// `angle` in radians, where 180 degrees are π. The product is computed in
// double and rounded once to Rep. A half turn is thus exactly the π of
// Rep.
template <std::floating_point Rep>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Radians<Rep> ToRadians(
    Degrees<Rep> angle) {
  return Radians<Rep>(static_cast<Rep>(static_cast<double>(angle.Value()) *
                                       std::numbers::pi / 180.0));
}

// `angle` in degrees, computed as ToRadians computes its result.
template <std::floating_point Rep>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Degrees<Rep> ToDegrees(
    Radians<Rep> angle) {
  return Degrees<Rep>(static_cast<Rep>(static_cast<double>(angle.Value()) *
                                       180.0 / std::numbers::pi));
}

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
