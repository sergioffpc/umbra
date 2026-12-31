// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Wrapping arithmetic: a multiply that drops what does not fit, on purpose.
// This file owns what wrapping is. It is the only way umbra's code overflows on
// purpose.
//
// What wrapping is. An integer type has a fixed number of bits, so it holds
// only so many numbers. 8 bits hold 0 to 255. But 200 · 3 is 600, which needs
// 10 bits. Wrapping keeps the lowest 8 bits, and drops the others:
//
//   600 in binary       10 0101 1000
//   the lowest 8 bits      0101 1000  = 88
//
// What is left is 600 − 2 · 256 = 88: the remainder of 600 divided by 256. The
// numbers wrap around: 256 becomes 0 again, 257 becomes 1, and so on.
//
// A mistake elsewhere. A size that wraps turns into a small number, and nothing
// says so. So the sanitizer builds, which test umbra, abort when an integer
// overflows, even an unsigned one, for which C++ allows it (-fsanitize=integer,
// cmake/UmbraSanitizers.cmake).
//
// Where it is meant. A hash is a number of fixed size that stands for data of
// any length. Different data almost always have different hashes, so comparing
// two hashes tells whether two pieces of data differ. umbra compares the parts
// of a scene this way (src/device/validation/check_digest.h). Its hash takes
// the data one byte at a time. It mixes the byte into the hash so far, then
// multiplies by a large constant, which spreads the byte over the higher bits.
// The product soon outgrows 64 bits, and the hash keeps the lowest 64. When the
// constant is odd, that loses nothing: two different numbers always give two
// different results. Generators of random numbers often multiply in the same
// way.
//
// The solution. Such code calls WrappingMul. The sanitizer builds let it
// overflow, and its name tells the reader that the overflow is meant. Only the
// multiply has a helper. Any other wrapping operation, such as an add or a
// shift, takes a helper of its own here.
//
// The formula. For a type of N bits, the result is the remainder of the product
// divided by 2ᴺ. That is written lhs · rhs mod 2ᴺ, or lhs · rhs modulo 2ᴺ.

#pragma once

#include <concepts>
#include <type_traits>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

// Exempts a function from the sanitizer check of unsigned overflow. The
// macro is internal to this header, which undefines it at its end.
#define UMBRA_INTERNAL_NO_SANITIZE_WRAPPING \
  __attribute__((no_sanitize("unsigned-integer-overflow")))

namespace umbra::base::quantity {

// The integer types the wrapping helpers accept: every one, signed or unsigned,
// of any width, but bool. A bool is not a number to multiply.
template <typename T>
concept WrappingInteger = std::integral<T> && !std::same_as<T, bool>;

namespace internal_wrapping {

// The unsigned type that the product of two T is computed in. It is never
// narrower than unsigned int. C++ turns a narrower operand into a signed int
// before it multiplies, and signed int arithmetic must not overflow.
template <WrappingInteger T>
using Unsigned = std::common_type_t<std::make_unsigned_t<T>, unsigned>;

}  // namespace internal_wrapping

// Returns lhs · rhs modulo 2ᴺ, where N is the width of T: the lowest N bits of
// the product. A signed T reads those same bits as a signed number.
template <WrappingInteger T>
UMBRA_INTERNAL_NO_SANITIZE_WRAPPING constexpr T WrappingMul(T lhs, T rhs) {
  using U = internal_wrapping::Unsigned<T>;
  return static_cast<T>(static_cast<U>(lhs) * static_cast<U>(rhs));
}

}  // namespace umbra::base::quantity

#undef UMBRA_INTERNAL_NO_SANITIZE_WRAPPING

UMBRA_ASSUME_NONNULL_END
