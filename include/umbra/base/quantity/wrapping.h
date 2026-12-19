// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Wrapping, or modular, integer arithmetic. It is the only way umbra's code
// overflows on purpose, in code such as random number generators and
// hashes. Ordinary arithmetic that overflows aborts the sanitizer test
// builds. These helpers are exempt, and state the intent at the call site.
//
// An N-bit integer type holds the residues modulo 2ᴺ. Wrapping arithmetic
// computes a · b exactly and keeps the low N bits. The result is its class
// in ℤ/2ᴺℤ. A renderer's generators and hashes are built on that ring:
//
// - a linear congruential step, which also advances the state of a
//   permuted congruential generator:
//
//     x' = (a · x + c) mod 2ᴺ
//
// - the multiply-and-xorshift rounds of an integer hash.
//
// Both rely on the carries past bit N − 1 being dropped. Multiplying by an
// odd constant is then a bijection of the N-bit values. A hash round thus
// loses no information.
//
// The sanitizer builds report unsigned overflow too
// (-fsanitize=integer, cmake/UmbraSanitizers.cmake). Outside these
// generators and hashes, unsigned overflow is a bug. These helpers are the
// one place exempt from that report. Only the multiply has a helper. Any
// other wrapping operation, such as an add or a shift, takes a helper of
// its own here.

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

// The integer types the wrapping helpers accept. They are every integral
// type, signed or unsigned, of any width, but bool. A bool has no modular
// arithmetic.
template <typename T>
concept WrappingInteger = std::integral<T> && !std::same_as<T, bool>;

namespace internal_wrapping {

// The unsigned type the arithmetic of T is computed in. It is never
// narrower than unsigned int. Integral promotion then cannot turn it into
// signed int arithmetic, which must not overflow.
template <WrappingInteger T>
using Unsigned = std::common_type_t<std::make_unsigned_t<T>, unsigned>;

}  // namespace internal_wrapping

// Returns lhs · rhs modulo 2ᴺ, where N is the width of T.
template <WrappingInteger T>
UMBRA_INTERNAL_NO_SANITIZE_WRAPPING constexpr T WrappingMul(T lhs, T rhs) {
  using U = internal_wrapping::Unsigned<T>;
  return static_cast<T>(static_cast<U>(lhs) * static_cast<U>(rhs));
}

}  // namespace umbra::base::quantity

#undef UMBRA_INTERNAL_NO_SANITIZE_WRAPPING

UMBRA_ASSUME_NONNULL_END
