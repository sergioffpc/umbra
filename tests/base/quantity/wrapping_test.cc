// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the wrapping multiply, which keeps the lowest N bits of a product
// (include/umbra/base/quantity/wrapping.h). It is a property test: it checks
// one property, true of every pair of N-bit integers, on many pairs that the
// test library generates.
//
// The property is that WrappingMul gives the product modulo 2ᴺ. The test
// computes the product a second way, exactly, in 128 bits, where no product of
// two 64-bit integers overflows. The conversion to the N-bit type then keeps
// the lowest N bits, as C++20 defines it.
//
// The property is stated once per type, for each width and sign whose
// arithmetic differs:
//
// - C++ turns an 8- or 16-bit operand into an int before it multiplies. The
//   helper must avoid that by computing in unsigned int.
// - A signed result reads the same N bits as a signed number.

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

// The property at 16 bits, signed. The operands are promoted to int, and the
// lowest 16 bits of the product are read as a signed number.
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

// The property at 64 bits, signed: the lowest 64 bits of the widest product,
// read as a signed number.
void IsTheProductModuloTwoToTheNOfInt64(std::int64_t lhs, std::int64_t rhs) {
  IsTheProductModuloTwoToTheN(lhs, rhs);
}
FUZZ_TEST(WrappingMulTest, IsTheProductModuloTwoToTheNOfInt64);

}  // namespace
}  // namespace umbra::base::quantity
