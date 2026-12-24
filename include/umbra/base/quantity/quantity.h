// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A quantity: a number whose type says its unit
// (docs/adr/0069-quantities-carry-their-unit.md). This file owns what a
// quantity and a unit are, and defines the units that umbra measures with.
//
// The problem. A plain number does not say what it measures. The size of a lamp
// in meters and the opening of its cone in degrees are both a float. The size
// of a buffer in bytes and its count of elements are both an integer. Code that
// adds one to the other, or passes them in the wrong order, still compiles. The
// image then comes out wrong, but not so wrong that anyone sees why.
//
// The solution. A Quantity<Unit, Rep> holds one number, of type Rep. Its type
// also names a unit. The compiler sees two units as two types, and refuses to
// mix them. The unit is an empty type, called a tag. It takes no memory, and no
// time as the program runs:
//
//   Quantity<Meter, float> size(0.5F);
//   size + size                     // 1 m
//   size * 2.0F                     // 1 m
//   size / Quantity<Meter, float>(0.25F)   // 2, a number without a unit
//   size + Quantity<Kelvin, float>(6500.0F)   // does not compile
//   size * size                     // does not compile
//
// Products. The last line fails on purpose. Meters times meters give square
// meters, which is another unit. Working out the unit of every product is
// called dimensional analysis, and umbra does none. Few products mean something
// in a renderer, so each of those is a function with a name.
//
// Conversions. A change of unit is a function with a name too: ToRadians and
// ToDegrees. So is the factor that an exposure stands for: ToLinearScale. A
// change of Rep, such as from double to float, may round the number. So it has
// to be written out as well: Meters<float>(length).
//
// Raw numbers. A raw number is one without its unit. It stands only at a
// boundary: where umbra calls a library, or writes the bytes of a file or of a
// network message. There the constructor makes a quantity from the number, and
// Value() reads the number back. That place is where a reader looks for the
// unit:
//
//   // The size a GPU allocation takes, in bytes as CUDA counts them.
//   cudaMalloc(&data, size.Value());
//
// On a GPU. A Quantity is single-source: one source that CPUs and GPUs both run
// (include/umbra/base/core/single_source.h). It is laid out in memory as its
// Rep alone, so a GPU reads it as the CPU wrote it.
//
// include/umbra/base/quantity/quantity_format.h writes a quantity for a person,
// with its unit. include/umbra/base/math/spaces.h does for positions what this
// file does for numbers: their type says which coordinate space they are in.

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

// How a unit scales for a person to read: whether 10 000 m is written as 10 km.
// It names the prefixes, or the divisions of time, that a value takes as it
// grows or shrinks (include/umbra/base/quantity/quantity_format.h).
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

// Meters are the unit of every length in render data, the scene as the devices
// read it. A scene file may count its lengths in another unit, such as
// centimeters. The render delegate converts them into meters as it reads the
// scene (include/umbra/render/frontend/delegate/meters.h).
struct Meter {
  static constexpr UnitScaling kScaling = UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "m";
};

// A length in meters.
template <typename Rep>
using Meters = Quantity<Meter, Rep>;

// Nanometers are the unit of every wavelength of light. The wavelength is what
// tells one pure color from another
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
// direction. A nit is one candela per square meter, cd/m². UsdLux, the part of
// USD that describes lights, states a light's emission in nits.
// include/umbra/render/frontend/delegate/light.h explains the units of light.
struct Nit {
  static constexpr UnitScaling kScaling = UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "cd/m²";
};

// A luminance in nits.
template <typename Rep>
using Nits = Quantity<Nit, Rep>;

// Candelas are the unit of luminous intensity: how much light a source sends
// one way. It counts the light within one unit of solid angle around a
// direction (include/umbra/render/backend/density/density.h). An IES profile, a
// file that describes a real lamp, measures the lamp in candelas
// (include/umbra/contract/prim/light.h).
struct Candela {
  static constexpr UnitScaling kScaling = UnitScaling::kSi;
  static constexpr std::string_view kSymbol = "cd";
};

// A luminous intensity in candelas.
template <typename Rep>
using Candelas = Quantity<Candela, Rep>;

// Kelvins are the unit of a color temperature. A blackbody is a body that glows
// only from its heat, and its temperature alone sets its color. So a
// temperature can name the color of a light
// (include/umbra/render/backend/spectrum/blackbody.h).
struct Kelvin {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "K";
};

// A temperature in kelvins.
template <typename Rep>
using Kelvins = Quantity<Kelvin, Rep>;

// Stops are the unit of an exposure, which makes light stronger or weaker. Each
// stop more doubles the light, and each stop less halves it. So 3 stops make it
// 2 · 2 · 2 = 8 times as strong, and 0 stops leave it as it is. The number of
// stops is not itself the factor: ToLinearScale gives the factor. A person
// reads an exposure in EV, the symbol photographers write a difference of
// exposure with.
struct Stop {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "EV";
};

// An exposure in stops.
template <typename Rep>
using Stops = Quantity<Stop, Rep>;

// The factor that `exposure` scales light by, a number without a unit. It is 1
// at 0 stops, and doubles with each stop: 2ᴱ for E stops. No other function
// turns stops into a factor.
template <std::floating_point Rep>
UMBRA_HOST_DEVICE [[nodiscard]] inline Rep ToLinearScale(Stops<Rep> exposure) {
  return std::exp2(exposure.Value());
}

// Radians are the unit of every angle in render data. Draw a circle of radius 1
// around the tip of an angle. The angle cuts an arc out of the circle, and the
// length of that arc is the angle in radians. The whole circle is 2π long, so:
//
//   turn      quarter   half   full
//   degrees      90      180    360
//   radians     π/2       π      2π
//
// The trigonometric functions take only radians
// (include/umbra/base/math/trigonometry.h). A person reads every angle in
// degrees, whatever unit holds it
// (include/umbra/base/quantity/quantity_format.h).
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
