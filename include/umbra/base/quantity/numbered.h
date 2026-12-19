// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a run numbers: its frames, a frame's render products, a product's
// sample passes and a pixel's samples, and the devices of a render node.
// This file owns their tags, and so the width each is counted in
// (docs/adr/0069-quantities-carry-their-unit.md, rule 3).
// include/umbra/base/quantity/index.h owns what an index and a count are.
//
// A run renders its frames one after another, and frame 0 is its first. A
// frame has one or more render products, in the order of the render
// settings. A product renders in sample passes: pass s draws sample s of
// every pixel (include/umbra/contract/pass/pass_counter.h). So the four nest:
//
//   run ─► frames ─► render products ─► sample passes ─► one sample a pixel
//
// Each is numbered from 0, and each number is 32 bits wide. The wire and
// the files hold them in 32 bits too
// (include/umbra/network/protocol/protocol.h). A film counts at most 2²⁴
// samples per pixel (include/umbra/contract/film/film_layout.h), so 32 bits
// hold every pass of a product.
//
// A sum of passes over several products, frames or render nodes is a total.
// A total may outgrow 32 bits, so it has a tag of its own, 64 bits wide. A
// count of one product's passes becomes a term of a total through TotalOf,
// and a total never becomes a count of one product's passes.
//
// The tags are single-source (include/umbra/base/core/single_source.h): a
// device reads a batch of passes as the host wrote it.

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/quantity/index.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// Is the tag of a run's frames. Frame 0 is the first frame the run renders.
struct Frame {
  using Rep = std::uint32_t;
};

// Is the tag of a frame's render products. Product 0 is the first product
// of the render settings.
struct Product {
  using Rep = std::uint32_t;
};

// Is the tag of a product frame's sample passes. Pass 0 draws sample 0 of
// every pixel.
struct Pass {
  using Rep = std::uint32_t;
};

// Is the tag of a pixel's samples.
struct Sample {
  using Rep = std::uint32_t;
};

// Is the tag of a render node's devices, in the order the render node holds
// them, which is the order its join gives
// (include/umbra/network/protocol/protocol.h). Device 0 is the first. What
// a device runs on is an identity instead: a NUMA node or a CUDA ordinal
// (include/umbra/base/identity/identity.h).
struct Device {
  using Rep = std::uint32_t;
};

// Is the tag of sample passes summed over several products, frames or
// render nodes.
struct SummedPass {
  using Rep = std::uint64_t;
};

// A frame's number in its run.
using FrameIndex = Index<Frame>;
// How many frames there are.
using FrameCount = Count<Frame>;
// A render product's number in its frame.
using ProductIndex = Index<Product>;
// How many render products there are.
using ProductCount = Count<Product>;
// A sample pass's number in its product frame.
using PassIndex = Index<Pass>;
// How many sample passes of one product frame there are.
using PassCount = Count<Pass>;
// How many samples a pixel holds, or takes.
using SampleCount = Count<Sample>;
// A device's position among its render node's devices.
using DeviceIndex = Index<Device>;
// How many sample passes there are over several products, frames or render
// nodes.
using PassTotal = Count<SummedPass>;

// Gives the passes that render `samples_per_pixel`. A pass draws one sample
// of every pixel, so a product has as many passes as samples per pixel.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr PassCount PassesOf(
    SampleCount samples_per_pixel) UMBRA_NONBLOCKING {
  return PassCount(samples_per_pixel.Value());
}

// Gives the samples that `passes` add to each pixel: one a pass.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr SampleCount SamplesIn(
    PassCount passes) UMBRA_NONBLOCKING {
  return SampleCount(passes.Value());
}

// Gives `passes` as a term of a total over products, frames or render
// nodes.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr PassTotal TotalOf(PassCount passes)
    UMBRA_NONBLOCKING {
  return PassTotal(passes.Value());
}

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
