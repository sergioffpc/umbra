// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the wrapping multiply (include/umbra/base/quantity/wrapping.h) as a
// property test. For every pair of N-bit integers, WrappingMul gives their
// product modulo 2ᴺ.
//
// The test computes the product exactly in 128 bits. No product of two
// 64-bit integers overflows there. The conversion to the N-bit type then
// reduces it to N bits. C++20 defines that conversion as taking the result
// modulo 2ᴺ.
//
// The property is stated once per type, for each width and sign whose
// arithmetic differs:
//
// - an 8- or 16-bit operand is promoted to int, which the helper must
//   avoid by computing in unsigned int;
// - a signed result is the two's complement residue.

#include "umbra/base/quantity/wrapping.h"

#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>

namespace umbra::base::quantity {
namespace {

// The 128-bit type with the sign of T, in which the product of two values
// of T is exact.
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

// Each checked type has a function of its own, since FUZZ_TEST names its
// test after a function. A template instance cannot be that function.
//
// The property at 8 bits, unsigned. The operands are promoted to int, where
// a product of two 8-bit values still fits.
void IsTheProductModuloTwoToTheNOfUint8(std::uint8_t lhs, std::uint8_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfUint8);

// The property at 16 bits, signed. The operands are promoted to int, and
// the 16-bit result is the two's complement residue of the product.
void IsTheProductModuloTwoToTheNOfInt16(std::int16_t lhs, std::int16_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfInt16);

// The property at 32 bits, unsigned: unsigned int, the type the helper
// computes in.
void IsTheProductModuloTwoToTheNOfUint32(std::uint32_t lhs, std::uint32_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfUint32);

// The property at 64 bits, unsigned: the widest product, exact only in
// 128 bits.
void IsTheProductModuloTwoToTheNOfUint64(std::uint64_t lhs, std::uint64_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfUint64);

// The property at 64 bits, signed: the two's complement residue of the
// widest product.
void IsTheProductModuloTwoToTheNOfInt64(std::int64_t lhs, std::int64_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfInt64);

}  // namespace
}  // namespace umbra::base::quantity
