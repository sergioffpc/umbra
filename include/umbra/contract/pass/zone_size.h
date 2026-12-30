// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How large a zone a device takes from the work at hand, when it renders each
// image tile through all its passes, as a CPU device does
// (docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md). A zone is
// a run of consecutive image tiles
// (include/umbra/contract/product/image_tiles.h). This file owns the size of a
// device's zone, and the smoothed average of a device's time.
//
// The problem. A render node takes zones from the coordinator node, each about
// as long as the whole render node needs for one film interval
// (src/coordinator/run/frame_passes.h). A render node may have several
// devices, such as the CPUs of a machine with two NUMA nodes. If the first
// device took each zone whole, the others would wait for the next one.
//
// The solution. The devices of a render node take smaller zones from the zones
// it holds. A device measures its time per pass of an image tile, and shows it
// to the others (include/umbra/contract/pass/takers.h). Its rate is one over
// that time. It takes its share by rate of the work at hand: the faster device
// takes more, and the slower takes less.
// include/umbra/contract/pass/share_by_rate.h says what the share is, with an
// example, and what it is until every device shows a time. The next zones come
// from less work at hand, so they shrink, down to single image tiles. A device
// alone takes each zone whole.
//
// No work at hand. A device may ask while its render node's feed holds no
// work, and other devices take. Its share of nothing is the least share, one
// pass of an image tile. So it takes one image tile of the zone that arrives
// next, and then its share of the rest.
//
// The first zone. A device that has measured nothing yet has no rate. It takes
// one image tile for each of its threads, and measures its time on them.
//
// The start of a product. The devices do not all reach a product at once. The
// first to come sees no other device, and would take a zone as if it were
// alone. So while devices are still to come, a device's first zone of the
// product is one image tile for each of its threads.
//
// Its time. The threads of a device render image tiles side by side. So the
// time of the device per pass of an image tile is the time that a thread takes,
// divided by its threads: the device renders that many in the same time.
//
// The smoothed average. A step may take longer for a reason that has nothing
// to do with its image tiles, such as another program that uses the machine for
// a moment. If the next zone followed that one time, it would be far too small.
// So the device keeps an average of its time per sample, one pass of one pixel,
// and moves it only half of the way to each new time. From an average of
// 10 µs, a step at 30 µs moves it to 20 µs. A step at 10 µs then moves it to
// 15 µs. Older times fade, and one odd time changes little. With t the newest
// time, a the average, and α the part of the way it moves, 1/2 here
// (kSampleTimeWeight):
//
//   a ← a + α·(t − a)
//
// The device keeps the average for the whole run. Its time per pass of an image
// tile is that time multiplied by the pixels of an image tile.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/share_by_rate.h"
#include "umbra/contract/pass/takers.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// No limit of image tiles.
inline constexpr base::quantity::ImageTileCount kAllImageTiles(
    std::numeric_limits<std::uint32_t>::max());

// α: the part of the way that a device's smoothed time per sample moves to the
// time of its newest step, from 0 to 1.
inline constexpr double kSampleTimeWeight = 0.5;

// How large a zone a device takes, at most: no more image tiles than
// `image_tiles`, and no more than `work` covers with their passes. A zone
// holds at least one image tile.
struct ZoneLimit {
  base::quantity::ImageTileCount image_tiles = kAllImageTiles;
  base::quantity::ImageTilePassTotal work = kAllWork;

  // The image tiles of a zone cut from `available` image tiles whose passes
  // are `passes` each: at most `available`, at least one when there is one.
  [[nodiscard]] base::quantity::ImageTileCount Of(
      base::quantity::ImageTileCount available,
      base::quantity::PassCount passes) const {
    const std::uint64_t covered =
        passes == base::quantity::PassCount()
            ? available.Value()
            : std::max<std::uint64_t>(work.Value() / passes.Value(), 1);
    return base::quantity::ImageTileCount(
        static_cast<std::uint32_t>(std::min<std::uint64_t>(
            {covered, image_tiles.Value(), available.Value()})));
  }
};

// What a device knows of the work at hand and of the other devices when it
// sizes a zone.
struct SharedWork {
  // The passes of image tiles at hand: those of the product left, or those
  // the render node's feed holds.
  base::quantity::ImageTilePassTotal left;
  // The devices taking zones of the product now, this one excluded, and their
  // rates.
  OtherTakers others;
  // Whether devices the product expects are still to come.
  Company company = Company::kHere;
};

// The size of one device's zones, over the whole run, as the file description
// says. Thread-compatible: the device calls it under its own lock.
class ZoneSize {
 public:
  // The zones of a device of `first` threads, whose image tiles hold
  // `image_tile_pixels` pixels. Its first zone is `first` image tiles.
  ZoneSize(base::quantity::ImageTileCount first,
           base::quantity::PixelCount image_tile_pixels)
      : first_(std::max(first, base::quantity::ImageTileCount(1))),
        image_tile_pixels_(
            std::max(image_tile_pixels, base::quantity::PixelCount(1))) {}

  // Says that the device starts a product. Until it measures a step of it, it
  // may be ahead of the devices to come (Company).
  void Begin() { product_ = Product::kStarting; }

  // The device's time per pass of an image tile, at its smoothed time per
  // sample. None before its first measure of the run.
  [[nodiscard]] std::optional<std::chrono::duration<double>> ImageTilePassTime()
      const {
    if (!sample_time_.has_value()) {
      return std::nullopt;
    }
    return *sample_time_ * static_cast<double>(image_tile_pixels_.Value());
  }

  // The largest zone the device takes next, given `shared`: its share by rate
  // of the work at hand. Its first zone of the run, and its first of a product
  // that other devices are still to join, is `first` image tiles.
  [[nodiscard]] ZoneLimit Next(const SharedWork& shared) const;

  // Folds into the smoothed time per sample the `time` in which the device
  // rendered `samples` samples: the time of its threads, divided by them.
  // Nothing for no sample.
  void Rendered(base::quantity::SampleTotal samples,
                std::chrono::duration<double> time);

 private:
  // The image tiles of the first zone.
  base::quantity::ImageTileCount first_;
  // The pixels of an image tile.
  base::quantity::PixelCount image_tile_pixels_;
  // The smoothed time per sample of the device. None before its first
  // measure.
  std::optional<std::chrono::duration<double>> sample_time_;
  // Whether the device has measured a step since Begin.
  enum class Product : std::uint8_t { kStarting, kStarted };
  Product product_ = Product::kStarting;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
