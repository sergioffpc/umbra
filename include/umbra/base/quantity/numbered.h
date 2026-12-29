// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a run numbers: its frames, and the parts that each frame is rendered in.
// This file owns their tags, the types that say what an index or a count
// numbers (docs/adr/0069-quantities-carry-their-unit.md, rule 3).
// include/umbra/base/quantity/index.h owns what an index, a count and a tag
// are.
//
// The parts of a run. A run is one render, from its start to its end. Its work
// splits step by step:
//
// - A run renders frames, one after another. A frame is one image of an
//   animation, or the only one.
// - A frame has one or more render products. A render product is an image file
//   that the frame writes.
// - A render product is rendered in sample passes. A sample is one try at the
//   light that a pixel receives. One try is rough, so a pixel averages many.
// - A sample pass takes one sample of every pixel: pass s takes sample s
//   (include/umbra/contract/pass/image_tile_counter.h).
//
//   run ─► frames ─► render products ─► sample passes ─► one sample per pixel
//
// Numbers and widths. Each part is numbered from 0. The render products are in
// the order of the render settings, the part of the scene that asks for them.
// Each number is 32 bits wide, in memory, in the files and between machines
// (include/umbra/network/protocol/protocol.h). That is wide enough: umbra
// counts at most 2²⁴ samples per pixel
// (include/umbra/contract/film/film_layout.h), and a product has one pass for
// each of them.
//
// Totals. A total sums the passes of several products, frames or render nodes.
// Such a sum may outgrow 32 bits, so it has a tag of its own, 64 bits wide.
// TotalOf turns a count of one product's passes into a part of a total. A total
// never becomes a count of one product's passes.
//
// Other tags. Several modules also count a product's pixels and channels, a
// device's batches and dropped samples, a run's render nodes, a connection's
// TCP segments, and the motion samples of a moving thing. Those modules share
// no module below this one that could hold the tags, so they are here.
//
// The tags are single-source, for CPUs and GPUs
// (include/umbra/base/core/single_source.h): a device reads a batch of passes
// as the host wrote it.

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

// Is the tag of the motion samples of a moving thing: its transforms or its
// points at times equally spaced over the shutter
// (include/umbra/base/quantity/shutter_time.h). A thing that does not move
// has one.
struct MotionSample {
  using Rep = std::uint32_t;
};

// Is the tag of the render nodes of a run. A render node itself is an
// identity (include/umbra/base/identity/identity.h): this tag only counts
// them.
struct RenderNode {
  using Rep = std::uint32_t;
};

// Is the tag of sample passes summed over several products, frames or
// render nodes.
struct SummedPass {
  using Rep = std::uint64_t;
};

// Is the tag of the batches that a device's log records
// (include/umbra/contract/pass/batch_log.h). A batch holds at least one
// pass, so 32 bits hold every batch of a product.
struct Batch {
  using Rep = std::uint32_t;
};

// Is the tag of samples summed over pixels, such as the samples a device
// dropped as not finite: one pass of one pixel each. A sum over every pixel
// may outgrow 32 bits, so it is 64 bits wide.
struct SummedSample {
  using Rep = std::uint64_t;
};

// Is the tag of the pixels of an image: of a data window, or of a film.
struct Pixel {
  using Rep = std::uint64_t;
};

// Is the tag of the image tiles of a data window: the squares of pixels that
// a CPU thread renders, numbered along the product's image tile order
// (include/umbra/contract/product/image_tiles.h). Image tile 0 is the first of
// the path.
struct ImageTile {
  using Rep = std::uint32_t;
};

// Is the tag of the passes of image tiles, summed over the image tiles: one
// pass of one image tile each. A pass of an image of 1000 image tiles is 1000
// of them. A sum over a large image and many passes may outgrow 32 bits, so it
// is 64 bits wide.
struct ImageTilePass {
  using Rep = std::uint64_t;
};

// Is the tag of the channels of a render var: the floats of its value at
// one pixel. A depth has 1, a color 3 and a color with its alpha 4
// (include/umbra/contract/product/render_vars.h).
struct Channel {
  using Rep = std::uint32_t;
};

// Is the tag of the TCP segments a connection sends
// (include/umbra/network/transport/connection.h).
struct TcpSegment {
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
// How many devices there are.
using DeviceCount = Count<Device>;
// How many render nodes there are.
using RenderNodeCount = Count<RenderNode>;
// How many batches there are.
using BatchCount = Count<Batch>;
// How many samples there are over several pixels.
using SampleTotal = Count<SummedSample>;
// A pixel's position in its data window, counted row by row from the top
// left.
using PixelIndex = Index<Pixel>;
// How many pixels there are.
using PixelCount = Count<Pixel>;
// An image tile's number in its product's image tile order.
using ImageTileIndex = Index<ImageTile>;
// How many image tiles there are.
using ImageTileCount = Count<ImageTile>;
// How many passes of image tiles there are, over several image tiles.
using ImageTilePassTotal = Count<ImageTilePass>;
// How many channels there are.
using ChannelCount = Count<Channel>;
// How many TCP segments there are.
using SegmentCount = Count<TcpSegment>;
// How many motion samples there are.
using MotionSampleCount = Count<MotionSample>;
// How many sample passes there are over several products, frames or render
// nodes.
using PassTotal = Count<SummedPass>;

// Gives the passes that render `samples_per_pixel`. A pass draws one sample
// of every pixel, so a product has as many passes as samples per pixel.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr PassCount PassesOf(
    SampleCount samples_per_pixel) UMBRA_NONBLOCKING {
  return PassCount(samples_per_pixel.Value());
}

// Gives the samples that `passes` add to each pixel: one per pass.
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
