// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the wrapping multiply (include/umbra/core/wrapping.h) as a property
// test: for every pair of N-bit integers, WrappingMul is their product
// modulo 2ᴺ. The product is computed exactly in 128 bits, where no product
// of two 64-bit integers overflows, and reduced to N bits by the conversion
// to the N-bit type, which C++20 defines as taking the result modulo 2ᴺ. The
// property is stated once per type, for the widths and signs whose
// arithmetic differs: an 8- or 16-bit operand is promoted to int, whose
// product of two large values overflows, which the helper must avoid, and a
// signed result is the two's complement residue.

#include "umbra/core/wrapping.h"

#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>

namespace umbra::core {
namespace {

// The 128-bit type of T's sign, in which the product of two values of T is
// exact.
template <typename T>
using Exact =
    std::conditional_t<std::is_signed_v<T>, __int128, unsigned __int128>;

// The property: WrappingMul of lhs and rhs is their exact product reduced
// to the N bits of T.
template <WrappingInteger T>
void IsTheProductModuloTwoToTheN(T lhs, T rhs) {
  const Exact<T> product =
      static_cast<Exact<T>>(lhs) * static_cast<Exact<T>>(rhs);
  EXPECT_EQ(WrappingMul(lhs, rhs), static_cast<T>(product));
}

// The property for each type checked, a function of its own because
// FUZZ_TEST names its test after a function, which a template instance
// cannot be. 8 bits: unsigned operands promoted to int.
void IsTheProductModuloTwoToTheNOfUint8(std::uint8_t lhs, std::uint8_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfUint8);

// 16 bits: signed operands promoted to int, whose product of two large
// values overflows.
void IsTheProductModuloTwoToTheNOfInt16(std::int16_t lhs, std::int16_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfInt16);

// 32 bits: unsigned int, the type the helper computes in.
void IsTheProductModuloTwoToTheNOfUint32(std::uint32_t lhs, std::uint32_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfUint32);

// 64 bits, unsigned: the widest product, exact only in 128 bits.
void IsTheProductModuloTwoToTheNOfUint64(std::uint64_t lhs, std::uint64_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfUint64);

// 64 bits, signed: the two's complement residue of the widest product.
void IsTheProductModuloTwoToTheNOfInt64(std::int64_t lhs, std::int64_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfInt64);

}  // namespace
}  // namespace umbra::core
