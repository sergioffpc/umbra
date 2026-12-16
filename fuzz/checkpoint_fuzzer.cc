// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the read of a checkpoint (resume::ReadCheckpoint,
// include/umbra/resume/resume.h): what umbra makes of the parts of the
// OpenEXR file a run directory holds, which outlives the build that wrote it
// and may be anyone's. Its input is that file as fuzz/memory_exr.h lays it
// out, behind the OpenImageIO bridge's functions. See fuzz/fuzz.h for
// fuzzing.
//
// On any file, ReadCheckpoint gives a checkpoint or fails with
// kUnavailable. A checkpoint it gives whose products hold no pass beyond
// their samples per pixel, the only ones a run resumes from, makes a round
// trip: written by WriteCheckpoint, it reads again, and is written into the
// same bytes. The first writing need not be the input's bytes, since the
// parts of an input may come in any order and hold other attributes.
//
// 1. Read the input.
// 2. Write what it gives, unless no checkpoint can hold it: a product whose
//    vars do not cover its data window, or of no counts.
// 3. Read that and write it again, and compare the two writings.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "fuzz.h"
#include "memory_exr.h"
#include "umbra/core/error.h"
#include "umbra/render/checkpoint.h"
#include "umbra/resume/checkpoint_file.h"
#include "umbra/resume/resume.h"

namespace umbra::fuzz {
namespace {

using core::ErrorCode;
using resume::StoredCheckpoint;

// The path the checkpoint is read from and written to, which names it in
// errors only.
constexpr std::string_view kPath = "checkpoint";

// Whether every product of `stored` holds passes of its own only, below its
// samples per pixel: a run resumes from no other.
bool HoldsItsOwnPasses(const StoredCheckpoint& stored) {
  return std::ranges::all_of(
      stored.frame.products, [](const render::CheckpointProduct& product) {
        const auto ranges = product.ranges.ranges();
        return ranges.empty() || ranges.back().end <= product.samples_per_pixel;
      });
}

// Writes `stored`, reads it back and checks that it is written the same.
void RoundTrip(const StoredCheckpoint& stored) {
  const auto written =
      resume::WriteCheckpoint(kPath, stored.identity, stored.frame);
  if (!written.has_value()) {
    const ErrorCode code = written.error().code();
    Require(code == ErrorCode::kInternal || code == ErrorCode::kUnavailable,
            "a checkpoint that cannot be written fails with kInternal or "
            "kUnavailable");
    return;
  }
  const std::span<const std::byte> file = ExrFile();
  const std::vector<std::byte> first(file.begin(), file.end());
  const auto again = resume::ReadCheckpoint(kPath);
  Require(again.has_value(), "a checkpoint written reads back");
  Require(
      resume::WriteCheckpoint(kPath, again->identity, again->frame).has_value(),
      "a checkpoint read back can be written again");
  Require(std::ranges::equal(ExrFile(), first),
          "a checkpoint read back is written the same");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point libFuzzer calls with each input, `size` bytes at `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  umbra::fuzz::SetExrFile(umbra::fuzz::InputBytes(data, size));
  const auto stored = umbra::resume::ReadCheckpoint(umbra::fuzz::kPath);
  if (!stored.has_value()) {
    umbra::fuzz::Require(
        stored.error().code() == umbra::core::ErrorCode::kUnavailable,
        "a file that is no checkpoint fails with kUnavailable");
    return 0;
  }
  if (umbra::fuzz::HoldsItsOwnPasses(*stored)) {
    umbra::fuzz::RoundTrip(*stored);
  }
  return 0;
}
