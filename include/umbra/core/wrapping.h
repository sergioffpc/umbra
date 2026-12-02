// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Wrapping (modular) integer arithmetic: the only way umbra's code overflows
// on purpose, for code such as random number generators and hashes.
// Ordinary arithmetic that overflows aborts the sanitizer test builds; these
// helpers are exempt and state the intent at the call site.
//
// An N-bit integer type holds the residues modulo 2ᴺ: wrapping arithmetic
// computes a + b, a − b and a · b exactly and keeps the low N bits, the
// result's class in ℤ/2ᴺℤ. The generators and hashes of a renderer are
// built on that ring: a linear congruential step x' = (a · x + c) mod 2ᴺ,
// which also advances the state of a permuted congruential generator, and
// the multiply-and-xorshift rounds of an integer hash rely on the carries
// past bit N − 1 being dropped. Multiplying by an odd constant is then a
// bijection of the N-bit values, so a hash round loses no information.
//
// The sanitizer builds (-fsanitize=integer, cmake/UmbraSanitizers.cmake)
// report unsigned overflow too, since outside these generators and hashes
// it is a bug; the helpers are the one place exempt from that report.

#ifndef UMBRA_CORE_WRAPPING_H_
#define UMBRA_CORE_WRAPPING_H_

#include <concepts>
#include <limits>
#include <type_traits>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

// Exempts a function from the sanitizer checks of intentional overflow:
// unsigned overflow, and bits shifted out of an unsigned left operand.
// Internal to this header, which undefines it at its end.
#define UMBRA_INTERNAL_NO_SANITIZE_WRAPPING \
  __attribute__((                           \
      no_sanitize("unsigned-integer-overflow", "unsigned-shift-base")))

namespace umbra::core {

// The integer types the wrapping helpers accept: every integral type, signed
// or unsigned, of any width, but bool, which has no modular arithmetic.
template <typename T>
concept WrappingInteger = std::integral<T> && !std::same_as<T, bool>;

namespace internal_wrapping {

// The unsigned type the arithmetic of T is computed in: never narrower than
// unsigned int, so that integral promotion cannot turn it into signed int
// arithmetic, which must not overflow.
template <WrappingInteger T>
using Unsigned = std::common_type_t<std::make_unsigned_t<T>, unsigned>;

}  // namespace internal_wrapping

// Returns lhs + rhs modulo 2ᴺ, where N is the width of T.
template <WrappingInteger T>
UMBRA_INTERNAL_NO_SANITIZE_WRAPPING constexpr T WrappingAdd(T lhs, T rhs) {
  using U = internal_wrapping::Unsigned<T>;
  return static_cast<T>(static_cast<U>(lhs) + static_cast<U>(rhs));
}

// Returns lhs − rhs modulo 2ᴺ, where N is the width of T.
template <WrappingInteger T>
UMBRA_INTERNAL_NO_SANITIZE_WRAPPING constexpr T WrappingSub(T lhs, T rhs) {
  using U = internal_wrapping::Unsigned<T>;
  return static_cast<T>(static_cast<U>(lhs) - static_cast<U>(rhs));
}

// Returns lhs · rhs modulo 2ᴺ, where N is the width of T.
template <WrappingInteger T>
UMBRA_INTERNAL_NO_SANITIZE_WRAPPING constexpr T WrappingMul(T lhs, T rhs) {
  using U = internal_wrapping::Unsigned<T>;
  return static_cast<T>(static_cast<U>(lhs) * static_cast<U>(rhs));
}

// Returns `value` shifted left by (shift modulo N) bits, where N is the width
// of T; the bits shifted out are discarded. A count of N or more is defined: a
// shift by N leaves `value` unchanged.
template <WrappingInteger T>
UMBRA_INTERNAL_NO_SANITIZE_WRAPPING constexpr T WrappingShl(T value,
                                                            unsigned shift) {
  using U = internal_wrapping::Unsigned<T>;
  // N − 1, all ones since N is a power of two: shift & kMask is shift mod N.
  constexpr unsigned kMask =
      std::numeric_limits<std::make_unsigned_t<T>>::digits - 1U;
  return static_cast<T>(static_cast<U>(value) << (shift & kMask));
}

}  // namespace umbra::core

#undef UMBRA_INTERNAL_NO_SANITIZE_WRAPPING

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CORE_WRAPPING_H_
