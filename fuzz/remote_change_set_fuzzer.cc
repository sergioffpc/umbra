// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the change set wire format of a distributed render
// (src/remote/change_set_wire.h). Its input is the change set a kChangeSet
// message carries after its header (src/remote/messages.h), which a worker
// reads from whatever answers at its coordinator's address. See fuzz/fuzz.h
// for fuzzing.
//
// On any payload, ReadChangeSet gives a change set or fails with
// kOutOfRange, and a change set it gives makes a round trip: written with
// WriteChangeSet, it reads again, and written again, it is the same bytes.
// The first writing may differ from the input, which the reader takes in
// more than one spelling (any nonzero byte says an optional value follows,
// and the padding of a point is any float); the writer spells each value
// one way, so from the first writing on the bytes are fixed.
//
// 1. Read the input.
// 2. Write the change set read, as the parts a connection sends one after
//    another, and join them; their size is the writer's.
// 3. Read the joined bytes, write them again, and compare.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "change_set_wire.h"
#include "fuzz.h"
#include "umbra/core/error.h"
#include "umbra/device/change_set.h"
#include "wire.h"

namespace umbra::fuzz {
namespace {

using remote::internal::ReadChangeSet;

// The bytes WriteChangeSet writes for `changes`, joined.
std::vector<std::byte> Written(const device::ChangeSet& changes) {
  remote::internal::WireWriter writer;
  remote::internal::WriteChangeSet(changes, writer);
  std::vector<std::byte> bytes;
  for (const std::span<const std::byte> part : writer.parts()) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  Require(bytes.size() == writer.size(),
          "the parts of a payload hold the bytes written");
  return bytes;
}

// Checks the round trip of `payload` through the reader and the writer.
void RoundTrip(std::span<const std::byte> payload) {
  const auto read = ReadChangeSet(payload);
  if (!read.has_value()) {
    Require(read.error().code() == core::ErrorCode::kOutOfRange,
            "a payload that does not read fails with kOutOfRange");
    return;
  }
  const std::vector<std::byte> first = Written(read->view());
  const auto again = ReadChangeSet(first);
  Require(again.has_value(), "a change set written reads again");
  Require(std::ranges::equal(Written(again->view()), first),
          "a change set read and written again is the same bytes");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point libFuzzer calls with each input, `size` bytes at `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  umbra::fuzz::RoundTrip(umbra::fuzz::InputBytes(data, size));
  return 0;
}
