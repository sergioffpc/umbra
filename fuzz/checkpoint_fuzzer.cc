// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the read of a checkpoint
// (coordinator::checkpoint::ReadCheckpoint,
// include/umbra/coordinator/checkpoint/resume.h). It tests what umbra makes of
// the parts of the OpenEXR file that a run directory holds. That file outlives
// the build that wrote it, and may be anyone's. The input is the file as
// fuzz/memory_exr.h lays it out, behind the OpenImageIO bridge's functions.
// See fuzz/fuzz.h for fuzzing.
//
// The contract. On any file, ReadCheckpoint gives a checkpoint or fails with
// kUnavailable. A run resumes only from a checkpoint whose products hold no
// pass beyond their samples per pixel. Such a checkpoint makes a round trip.
// WriteCheckpoint writes it, ReadCheckpoint reads it again, and it is
// written into the same bytes. The first writing need not equal the input's
// bytes. The parts of an input may come in any order and hold other
// attributes.
//
// 1. Read the input.
// 2. Write what it gives, unless no checkpoint can hold it. No checkpoint
//    holds a product whose vars do not cover its data window, or a product
//    of no counts.
// 3. Read that and write it again, and compare the two writings.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "fuzz.h"
#include "memory_exr.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/checkpoint/resume.h"

namespace umbra::fuzz {
namespace {

using base::core::ErrorCode;
using coordinator::checkpoint::StoredCheckpoint;

// The path that the checkpoint is read from and written to. It names the
// checkpoint in errors only.
constexpr std::string_view kPath = "checkpoint";

// Whether every product of `stored` holds only passes below its samples per
// pixel. A run resumes from no other checkpoint.
bool HoldsItsOwnPasses(const StoredCheckpoint& stored) {
  return std::ranges::all_of(
      stored.frame.products,
      [](const coordinator::checkpoint::CheckpointProduct& product) {
        // A range's end is one past its last pass, so it is at most the
        // number of the product's passes.
        return std::ranges::all_of(
            product.ranges.zones(),
            [&product](const contract::film::ZoneRanges& held) {
              return held.ranges.ranges().back().end <=
                     base::quantity::PassIndex() +
                         base::quantity::PassesOf(product.samples_per_pixel);
            });
      });
}

// Writes `stored`, reads it back and checks that it is written the same.
void RoundTrip(const StoredCheckpoint& stored) {
  const auto written = coordinator::checkpoint::WriteCheckpoint(
      kPath, stored.identity, stored.frame);
  if (!written.has_value()) {
    const ErrorCode code = written.error().code();
    Require(code == ErrorCode::kInternal || code == ErrorCode::kUnavailable,
            "a checkpoint that cannot be written fails with kInternal or "
            "kUnavailable");
    return;
  }
  const std::span<const std::byte> file = ExrFile();
  const std::vector<std::byte> first(file.begin(), file.end());
  const auto again = coordinator::checkpoint::ReadCheckpoint(kPath);
  Require(again.has_value(), "a checkpoint written reads back");
  Require(coordinator::checkpoint::WriteCheckpoint(kPath, again->identity,
                                                   again->frame)
              .has_value(),
          "a checkpoint read back can be written again");
  Require(std::ranges::equal(ExrFile(), first),
          "a checkpoint read back is written the same");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point that libFuzzer calls with each input, `size` bytes at
// `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  umbra::fuzz::SetExrFile(umbra::fuzz::InputBytes(data, size));
  const auto stored =
      umbra::coordinator::checkpoint::ReadCheckpoint(umbra::fuzz::kPath);
  if (!stored.has_value()) {
    umbra::fuzz::Require(
        stored.error().code() == umbra::base::core::ErrorCode::kUnavailable,
        "a file that is no checkpoint fails with kUnavailable");
    return 0;
  }
  if (umbra::fuzz::HoldsItsOwnPasses(*stored)) {
    umbra::fuzz::RoundTrip(*stored);
  }
  return 0;
}
