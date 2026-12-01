// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the tev display's packets (apps/umbra/tev.h): the float values a
// packet carries for a half var. tev shows what an OpenEXR file of half
// channels holds, so each value goes rounded to the nearest half, ties to
// even, and back to a float, as OpenEXR rounds when it writes a half.
//
// A half has 1 sign bit, 5 exponent bits and 10 fraction bits: its normals
// run from 2⁻¹⁴ to 65504, its subnormals are multiples of 2⁻²⁴ below 2⁻¹⁴,
// and a value at or beyond 65520, halfway from 65504 to 2¹⁶, rounds to
// infinity. The expected bits are a float's after that rounding, worked out
// apart from the code (Python's struct, format 'e', rounds the same way),
// so that a faster conversion is checked to send the very bytes the one
// value at a time did.

#include "tev.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace umbra::umbra {
namespace {

// The bytes of a packet before its values: its 4-byte size and its type.
constexpr std::size_t kHeaderBytes = 5;

// A float and the float its nearest half stands for, as bits.
struct Rounding {
  // The float sent.
  std::uint32_t value;
  // What the packet carries for it.
  std::uint32_t rounded;
};

// The 4 bytes of `bytes` from `offset` on, as the little-endian integer
// they hold.
std::uint32_t WordAt(std::span<const std::byte> bytes, std::size_t offset) {
  std::array<std::byte, sizeof(std::uint32_t)> word{};
  std::ranges::copy(bytes.subspan(offset, word.size()), word.begin());
  return std::bit_cast<std::uint32_t>(word);
}

// The bits of the floats `packet` carries after its header.
std::vector<std::uint32_t> ValuesOf(std::span<const std::byte> packet) {
  std::vector<std::uint32_t> bits;
  for (std::size_t offset = kHeaderBytes; offset < packet.size();
       offset += sizeof(std::uint32_t)) {
    bits.push_back(WordAt(packet, offset));
  }
  return bits;
}

TEST(PacketTest, PutHalvesRoundsEachValueToTheNearestHalf) {
  constexpr auto kRoundings = std::to_array<Rounding>({
      // Normals that a half holds exactly.
      {.value = 0x3F800000, .rounded = 0x3F800000},  // 1
      {.value = 0xC0200000, .rounded = 0xC0200000},  // -2.5
      {.value = 0x477FE000, .rounded = 0x477FE000},  // 65504, the largest
      // Normals rounded to the nearest half.
      {.value = 0x3DCCCCCD, .rounded = 0x3DCCC000},  // 0.1
      {.value = 0x477FEF00, .rounded = 0x477FE000},  // 65519
      // Ties, halfway between two halves, go to the even one.
      {.value = 0x3F801000, .rounded = 0x3F800000},  // 1 + 2⁻¹¹ to 1
      {.value = 0x3F803000, .rounded = 0x3F804000},  // 1 + 3·2⁻¹¹ to 1 + 2⁻⁹
      {.value = 0x477FF000, .rounded = 0x7F800000},  // 65520 to infinity
      // Subnormal halves, and what is too small for one.
      {.value = 0x3727C5AC, .rounded = 0x37280000},  // 10⁻⁵
      {.value = 0x33800000, .rounded = 0x33800000},  // 2⁻²⁴, the smallest
      {.value = 0x33000000, .rounded = 0x00000000},  // 2⁻²⁵, a tie, to 0
      {.value = 0x33C00000, .rounded = 0x34000000},  // 3·2⁻²⁵, a tie, to 2⁻²³
      {.value = 0x387FE000, .rounded = 0x38800000},  // just below 2⁻¹⁴
      {.value = 0x322BCC77, .rounded = 0x00000000},  // 10⁻⁸
      {.value = 0x000116C2, .rounded = 0x00000000},  // a subnormal float
      // Signed zeros, infinities and NaNs keep their sign.
      {.value = 0x00000000, .rounded = 0x00000000},
      {.value = 0x80000000, .rounded = 0x80000000},
      {.value = 0x7F800000, .rounded = 0x7F800000},
      {.value = 0xFF800000, .rounded = 0xFF800000},
      {.value = 0x7FC00000, .rounded = 0x7FC00000},
      {.value = 0xFFC00000, .rounded = 0xFFC00000},
  });
  std::vector<float> values;
  std::vector<std::uint32_t> expected;
  for (const Rounding& rounding : kRoundings) {
    values.push_back(std::bit_cast<float>(rounding.value));
    expected.push_back(rounding.rounded);
  }

  Packet packet;
  packet.Start(PacketType::kUpdateImageV3);
  packet.PutHalves(values);

  EXPECT_EQ(ValuesOf(packet.Seal()), expected);
}

TEST(PacketTest, PutHalvesAppendsEveryValueOfALongRowInOrder) {
  // A row of an 8K window of 4 channels, longer than any block a
  // conversion may take at a time, of values that differ from their halves.
  constexpr std::size_t kValues = 7680 * 4;
  std::vector<float> values(kValues);
  for (std::size_t index = 0; index < kValues; ++index) {
    // 1 + 2⁻¹¹ rounds to 1, 2 + 2⁻⁹ is a half: the values alternate.
    values[index] = index % 2 == 0 ? std::bit_cast<float>(0x3F801000U)
                                   : std::bit_cast<float>(0x40002000U);
  }

  Packet packet;
  packet.Start(PacketType::kUpdateImageV3);
  packet.PutHalves(values);
  packet.PutHalves(std::span(values).first(3));
  const std::span<const std::byte> bytes = packet.Seal();

  // Its size, its own included.
  EXPECT_EQ(WordAt(bytes, 0), bytes.size());
  const std::vector<std::uint32_t> bits = ValuesOf(bytes);
  ASSERT_EQ(bits.size(), kValues + 3);
  for (std::size_t index = 0; index < bits.size(); ++index) {
    ASSERT_EQ(bits[index], index % 2 == 0 ? 0x3F800000U : 0x40002000U)
        << "value " << index;
  }
}

}  // namespace
}  // namespace umbra::umbra
