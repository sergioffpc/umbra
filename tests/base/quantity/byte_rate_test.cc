// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/quantity/byte_rate.h on products worked by hand. A
// rate of bytes per second times a duration is a size in bytes. A rate
// does not mix with a size.

#include "umbra/base/quantity/byte_rate.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "umbra/base/quantity/quantity.h"

namespace umbra::base::quantity {
namespace {

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// A rate is not a size: the two do not add.
static_assert(Addable<BytesPerSecond, BytesPerSecond>);
static_assert(!Addable<BytesPerSecond, Bytes>);

// The product is known as the code compiles. A link of 100 Gbit/s carries
// 12.5 · 10⁹ bytes per second, and 6.25 · 10⁶ in a round trip of 500 µs.
static_assert(BytesIn(BytesPerSecond(12'500'000'000),
                      std::chrono::microseconds(500)) == Bytes(6'250'000));

// A rate times a duration is the bytes carried in it. 1000 B/s carry 2000
// bytes in 2 s, and 250 in a quarter of a second.
TEST(ByteRateTest, CarriesBytesOverADuration) {
  const BytesPerSecond rate(1000);
  EXPECT_EQ(BytesIn(rate, std::chrono::seconds(2)), Bytes(2000));
  EXPECT_EQ(BytesIn(rate, std::chrono::milliseconds(250)), Bytes(250));
  EXPECT_EQ(BytesIn(rate, std::chrono::duration<double>(0.0)), Bytes(0));
}

// The product rounds to the nearest byte. 3 B/s carry 1.5 bytes in half a
// second, which is 2 bytes, and 1.2 bytes in 0.4 s, which is 1.
TEST(ByteRateTest, RoundsToTheNearestByte) {
  const BytesPerSecond rate(3);
  EXPECT_EQ(BytesIn(rate, std::chrono::milliseconds(500)), Bytes(2));
  EXPECT_EQ(BytesIn(rate, std::chrono::milliseconds(400)), Bytes(1));
}

}  // namespace
}  // namespace umbra::base::quantity
