// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A rational is an exact ratio of two integers
// (docs/adr/0069-quantities-carry-their-unit.md, rule 9). This file owns
// what a rational is. Every exact ratio of umbra is one: a frame rate, and
// the width of a pixel over its height.
//
// A float holds no such ratio exactly. An NTSC frame rate is 24 frames per
// second slowed by 1000/1001: 24000 frames every 1001 seconds. As a float
// it is 23.976..., and a movie timed by it drifts.
//
// A Rational holds a numerator and a denominator, both signed 32-bit
// integers. The numerator carries the sign. The denominator is above 0 by
// invariant, which the constructor asserts in every build
// (docs/adr/0059-invariants-no-type-expresses-are-asserted.md).
//
// A rational keeps its terms as they are given. It does not reduce them, so
// a file's 48/2 is written back as 48/2. Two rationals still compare by
// the number they make: 48/2 equals 24/1.
//
// A file format and a library each have a rational of their own. OpenEXR's
// has an unsigned denominator, and FFmpeg's a signed one. Their bridges
// take and give a Rational, and convert inside
// (include/umbra/base/bridge/oiio/oiio.h,
// include/umbra/base/bridge/ffmpeg/movie.h).

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// An exact ratio, numerator / denominator. A default rational is 0/1.
class Rational {
 public:
  constexpr Rational() = default;

  // The ratio `numerator` / `denominator`. `denominator` is above 0. Two
  // raw integers at a boundary become a rational here, and nowhere
  // implicitly.
  constexpr explicit Rational(std::int32_t numerator, std::int32_t denominator)
      : numerator_(numerator), denominator_(denominator) {
    UMBRA_ASSERT(denominator > 0,
                 "a rational's denominator is above 0, and its numerator "
                 "carries the sign");
  }

  // The term above the line, for a boundary to hand over. It carries the
  // ratio's sign.
  [[nodiscard]] constexpr std::int32_t Numerator() const { return numerator_; }

  // The term below the line, for a boundary to hand over. It is above 0.
  [[nodiscard]] constexpr std::int32_t Denominator() const {
    return denominator_;
  }

  // Two rationals are equal when they are the same number, whatever their
  // terms: a/b equals c/d when a·d equals c·b. The products fit 64 bits, so
  // the comparison is exact.
  [[nodiscard]] friend constexpr bool operator==(Rational lhs, Rational rhs) {
    return static_cast<std::int64_t>(lhs.numerator_) * rhs.denominator_ ==
           static_cast<std::int64_t>(rhs.numerator_) * lhs.denominator_;
  }

 private:
  // The term above the line.
  std::int32_t numerator_ = 0;
  // The term below the line, above 0.
  std::int32_t denominator_ = 1;
};

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
