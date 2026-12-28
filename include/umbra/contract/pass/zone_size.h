// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How large a zone a device takes from the work at hand, when it renders each
// image tile through all its passes, as a CPU device does
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md). A zone is
// a run of consecutive image tiles
// (include/umbra/contract/product/image_tiles.h). This file owns the size of a
// device's zone.
//
// The problem. A render node takes zones from the coordinator node, each about
// as long as the whole render node needs for one film interval
// (src/coordinator/run/frame_passes.h). A render node may have several
// devices, such as the CPUs of a machine with two NUMA nodes. If the first
// device took each zone whole, the others would wait for the next one. And at
// the end of a product, a slower device that took the last image tiles would
// end the product last.
//
// The solution. The devices of a render node take smaller zones from the zones
// it holds. The work of a zone is its passes of image tiles: an image tile
// through 64 passes is 64 of them. A device measures its time per pass of an
// image tile, and takes the least of two numbers:
//
// - its share of the work at hand. While other devices take, the share is one
//   part in 2D of it, for D devices, until every device shows a time. Then it
//   follows the rates: L · r / (r + R) of the work L at hand, with r the
//   device's rate and R the others' rates added up.
// - the work that it finishes no later than the other devices finish the rest
//   (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
//   A slower device leaves the last image tiles to the faster ones.
//
// A device alone has neither limit, and takes each zone whole. A device that
// has measured nothing yet takes one image tile for each of its threads.
//
// The share. Say that 20 image tiles of 1 pass each are left, and that two
// devices take them. While the slow one, of 10 ms per pass of an image tile,
// renders 1, the fast one, of 1 ms, renders 10. So the slow one's share is 1
// image tile of every 11, and the fast one's 10. With L the work left, r the
// work that the device renders per second, and R that of all the others
// together:
//
//   share = ⌈L·r / (r + R)⌉
//
// A device shows its time to the others after its first zone
// (include/umbra/contract/pass/takers.h). Until all of them show one, nobody
// knows the rates, and the share is one part in 2D for D devices. The next
// zones come from less work left, so they shrink, down to single image tiles.
//
// The tail. The tail is the time at the end of a product in which devices
// without work wait for the last zones. The product ends with its last image
// tile, so one slow device can make it longer. Let 5 image tiles of 1 pass be
// left for the two devices above. Each column is 1 ms, and a dot is a device
// without work:
//
//   the slow one takes one:            the slow one takes none:
//     slow  ██████████                   slow  ·····
//     fast  ████······                   fast  █████
//
// The slow device's one image tile costs the product 5 ms. So a device takes
// only the work that it finishes before the other devices finish the rest, or
// at the same moment. Of 5, the slow one takes none, and steps aside
// (include/umbra/contract/pass/takers.h). With t the device's time per pass of
// an image tile, b the work it takes, and E(k) the time in which the others end
// what they render and then k more passes of image tiles
// (include/umbra/contract/pass/other_devices.h):
//
//   b·t ≤ E(L − b)
//
// Two devices have no such limit. One is a device that sees no other's time,
// such as a device alone. The other is the fastest, since no device would
// render the work that it leaves any sooner.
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
//
// Where the share comes from. Guided self-scheduling gives each of D processors
// 1/D of the work left. Factoring gives them half of that, so that the first to
// take, which may be slow, does not end last. umbra takes factoring's half
// until the devices show their times. After that, the share follows the rates,
// and the limit on the tail keeps a slow device from ending last.
//
// Sources:
// - Constantine D. Polychronopoulos and David J. Kuck, "Guided Self-Scheduling:
//   A Practical Scheduling Scheme for Parallel Supercomputers", IEEE
//   Transactions on Computers C-36(12), 1987, doi:10.1109/TC.1987.5009495; the
//   share of 1/D of what is left.
// - Susan Flynn Hummel, Edith Schonberg and Lawrence E. Flynn, "Factoring: A
//   Method for Scheduling Parallel Loops", Communications of the ACM 35(8),
//   1992, doi:10.1145/135226.135232; half of that share.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/other_devices.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// No limit of image tiles, and no limit of work.
inline constexpr base::quantity::ImageTileCount kAllImageTiles(
    std::numeric_limits<std::uint32_t>::max());
inline constexpr base::quantity::ImageTilePassTotal kAllWork(
    std::numeric_limits<std::uint64_t>::max());

// α: the part of the way that a device's smoothed time per sample moves to the
// time of its newest step, from 0 to 1.
inline constexpr double kSampleTimeWeight = 0.5;

// How large a zone a device takes, at most: no more image tiles than
// `image_tiles`, and no more than `work` covers with their passes. A zone
// holds at least one image tile, unless `work` is none: the device then takes
// no zone.
struct ZoneLimit {
  base::quantity::ImageTileCount image_tiles = kAllImageTiles;
  base::quantity::ImageTilePassTotal work = kAllWork;

  // Whether the device takes no zone.
  [[nodiscard]] bool IsNone() const {
    return work == base::quantity::ImageTilePassTotal();
  }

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
  // The devices taking zones of the product now, this one included.
  base::quantity::DeviceCount devices{1};
  // The devices taking zones of the product now, this one excluded. Their
  // times are per pass of an image tile.
  OtherDevices others;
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

  // The largest zone the device takes next, given `shared`: the least of its
  // share and of the work it finishes in time. Its first zone of the run, and
  // its first of a product that other devices are still to join, is `first`
  // image tiles. It may be none: the device then leaves the work to the
  // others.
  [[nodiscard]] ZoneLimit Next(const SharedWork& shared) const;

  // Folds into the smoothed time per sample the `time` in which the device
  // rendered `samples` samples: the time of its threads, divided by them.
  // Nothing for no sample.
  void Rendered(base::quantity::SampleTotal samples,
                std::chrono::duration<double> time);

 private:
  // The share of the work at hand of a device of `time` per pass of an image
  // tile. No limit for a device alone, or before any work is at hand.
  [[nodiscard]] static base::quantity::ImageTilePassTotal ShareOf(
      const SharedWork& shared, std::chrono::duration<double> time);
  // The most work of `shared` that a device of `time` finishes no later than
  // the others finish the rest. It may be none. No limit for the fastest
  // device, or before any work is at hand.
  [[nodiscard]] static base::quantity::ImageTilePassTotal InTime(
      const SharedWork& shared, std::chrono::duration<double> time);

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
