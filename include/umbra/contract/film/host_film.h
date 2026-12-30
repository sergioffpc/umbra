// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The device film, on its way from a device to the host. The host is the part
// of umbra that runs outside the devices. This file owns the device film, how
// the host merges several of them, and swap and zero.
//
// The problem. The devices of a machine render different samples of the same
// pixels, each into a device film in its own memory
// (include/umbra/device/pipeline/device.h). The image needs the samples of all.
// But a device changes its film all the time, and the host would read numbers
// that are half updated.
//
// The solution. Between two batches of samples, a device's film is at rest. The
// device then copies it into host memory, into a HostFilm. The host merges the
// HostFilms. The layout of a film and its running mean are in
// include/umbra/contract/film/film_layout.h, and sample passes in
// include/umbra/contract/pass/image_tile_counter.h.
//
//   cpu0: device film ──▶ HostFilm ──┐
//                                    ├── merge ──▶ partial film
//   cpu1: device film ──▶ HostFilm ──┘
//
// The merge. Say that cpu0 took 1 sample of a pixel, of value 4, and cpu1 took
// 3, of mean 0. The mean of 4 and 0 is 2, which is wrong: it counts the one
// sample of cpu0 as much as the three of cpu1. So each mean counts as often as
// it has samples: (1·4 + 3·0) / 4 = 1. That is the mean of all 4 samples. With
// μᵢ and nᵢ the mean and the count of the pixel in film i:
//
//   μ = Σᵢ nᵢ·μᵢ / Σᵢ nᵢ      n = Σᵢ nᵢ
//
// The host reaches it film by film, with the running mean's update. The films
// merge in the order of the devices, so the same films give the same image. Two
// runs match only up to rounding. Each device sizes its batches by the time it
// measures, and a mean rounds a little differently for other batches.
//
// Swap and zero. A render node sends what its devices rendered to the
// coordinator node a part at a time, as partial films
// (include/umbra/network/service/render_node.h). No sample may be in two of
// them, or it would count twice. If a device kept its film after a copy, the
// next copy would hold the old samples again. Taking them out of a mean by
// subtraction loses precision. So the device starts again from nothing:
//
// 1. A partial film falls due (include/umbra/contract/product/film_schedule.h).
// 2. Each device finishes its batch, hands its film over, and counts its own
//    film as empty: it holds 0 passes. The next batch replaces the old numbers.
// 3. The HostFilm adds the film to what the device handed over before
//    (HostFilm::Add).
// 4. The merge takes what every HostFilm holds, and empties it (TakeFilms).
//
//   device film     passes 0–3 ──┐   passes 8–11 ──┐    ...
//                                │ zero            │ zero
//   partial films                └─▶ 0–3           └─▶ 8–11
//
// So every pass that is handed over is in one partial film, whole.
//
// Zones. A device renders the zones that it is handed, each a patch of the
// image (include/umbra/contract/film/zone_passes.h). Its film, the HostFilm
// and the merge cover the whole data window, since a zone may lie
// anywhere in it. A pixel outside the zones of a film has a count of 0, so the
// merge takes nothing from it. What a render node sends is smaller: the pixels
// of the partial film's zones, and no other
// (include/umbra/contract/film/zone_pixels.h).
//
// Memory from frame to frame. A film of 48 bytes per pixel takes 398 MB at 4K.
// The operating system gives such memory page by page, as the program first
// touches it. That takes longer than the copy from a GPU that fills the film.
// So when a frame ends, its HostFilms give their memory up (Release), and those
// of the next frame take it (Reuse). FilmCarry brings the two together
// (include/umbra/contract/film/film_carry.h). The old numbers stay in the
// memory, but no one reads them: the film holds no pass, and the first
// hand-over writes over them all.

#pragma once

#include <atomic>
#include <cstddef>
#include <expected>
#include <mutex>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/frame_parameters.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// The counts that weigh the pixels of a fold, one per pixel folded. Each
// count is a float of a count plane.
struct PixelCounts {
  // n: each pixel's samples in the film that receives the fold.
  std::span<const float> held;
  // m: each pixel's samples in the film being folded in.
  std::span<const float> added;
};

// Folds one plane of a film into the same plane of another film of the
// product. `held` holds the plane's values in one film, and `added` in the
// other. The result goes to `into`, which may be `held`.
// - A plane of means: each value μ of `held` and x of `added` becomes
//   μ + (x − μ)·m / (n + m) (UpdateMean). n and m are the pixel's counts in
//   `counts`.
// - A plane of ranked entries is left as it is. No film holds one
//   (PlanFilm).
// The spans hold the same whole pixels, as many as `counts` gives. Host
// code, outside the hot path.
void FoldPixels(const FilmPlane& plane, std::span<const float> held,
                std::span<const float> added, const PixelCounts& counts,
                std::span<float> into);

// Folds the film `added` into the film `into`. Both films belong to one
// product, are laid out as `layout`, and hold at least one pass. Each var
// plane folds as FoldPixels folds it. Then each pixel's count becomes the
// sum of both counts. Host code, outside the hot path.
void FoldFilm(std::span<float> into, std::span<const float> added,
              const FilmLayout& layout);

// A film held in render buffers rather than in one array, as a partial film
// is. The caller owns the memory, on the host.
struct FilmBuffers {
  // The count plane: one float per pixel of the data window.
  std::span<float> counts;
  // The vars' buffers, in the order of the layout's planes. Each is laid out
  // as its plane.
  std::span<const product::FilmVar> vars;
};

// A film as the host reads it from a HostFilm.
struct FilmView {
  // The count plane, then the means, plane after plane, as the product's
  // FilmLayout lays them out.
  std::span<const float> means;
  // The passes the means average, as passes of image tiles. It is 0 when the
  // device rendered no pass, and the means are then meaningless.
  base::quantity::ImageTilePassTotal passes;
  // How many passes they are in each zone. It is null for a film read from
  // elsewhere than a HostFilm, whose passes are not known zone by zone.
  const ZonePasses* UMBRA_NULLABLE zones = nullptr;
};

// The memory of a HostFilm, without the passes it held: what Release gives
// up and Reuse takes. Its floats are those of the frame before, and mean
// nothing to the film that takes them.
struct FilmStorage {
  // The film's means, as HostFilm holds them.
  std::vector<float> means;
  // Where Add copies a film handed over, before Add folds it in.
  std::vector<float> added;
};

// The host's copy of one device's film, for one render product. The device
// writes it, from the host thread that drives the device. Another thread
// takes it into a partial film. A lock guards it, so that thread never sees
// half a copy. The device takes the lock once per copy, off the hot path.
// passes() needs no lock.
class HostFilm {
 public:
  // Replaces what it holds with a film laid out as `layout`, which averages
  // the passes of `passes` in each zone. `copy` writes the film. It is callable
  // as std::expected<void, base::core::Error>(std::span<float>), and receives
  // the layout's floats, under the lock. When `copy` fails, the HostFilm holds
  // no pass, and Write returns the failure. Write allocates when the film
  // grows.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> Write(
      const FilmLayout& layout, const ZonePasses& passes, const Copier& copy)
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    means_.resize(static_cast<std::size_t>(layout.floats.Value()));
    std::expected<void, base::core::Error> copied =
        copy(std::span<float>(means_));
    zone_passes_ = copied.has_value() ? passes : ZonePasses();
    Publish();
    return copied;
  }

  // Adds a film handed over to what it holds, for swap and zero.
  // The film is laid out as `layout`, and averages the passes of `passes` in
  // each zone. A pixel of a zone that `passes` does not hold has a count of 0.
  // `copy` writes it, as in Write. The HostFilm then holds one film of the
  // passes of both:
  // - each pixel's values fold as their plane's kind says, weighted by the
  //   pixel's counts in both films (FoldPixels);
  // - each pixel's count is the sum of both counts.
  // When `copy` fails, the HostFilm keeps what it held, and Add returns the
  // failure. Add allocates when the film grows.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> Add(
      const FilmLayout& layout, const ZonePasses& passes, const Copier& copy)
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    const bool holds = !zone_passes_.IsEmpty();
    std::vector<float>& into = holds ? added_ : means_;
    into.resize(static_cast<std::size_t>(layout.floats.Value()));
    std::expected<void, base::core::Error> copied =
        copy(std::span<float>(into));
    if (!copied.has_value()) {
      return copied;
    }
    if (holds) {
      FoldFilm(means_, added_, layout);
    }
    zone_passes_.Add(passes);
    Publish();
    return copied;
  }

  // Calls `read`, callable as void(const FilmView&), on what it holds,
  // under the lock. The view and its zones are valid during the call only.
  template <typename Reader>
  void Read(const Reader& read) const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{
        .means = means_,
        .passes = ImageTilePasses(zone_passes_),
        .zones = &zone_passes_,
    });
  }

  // Reads as Read does, then holds no pass, under the same lock. So nothing
  // handed over is taken twice.
  template <typename Reader>
  void Take(const Reader& read) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{
        .means = means_,
        .passes = ImageTilePasses(zone_passes_),
        .zones = &zone_passes_,
    });
    zone_passes_ = ZonePasses();
    Publish();
  }

  // How many passes of image tiles it holds. It takes no lock, so it never
  // waits for a copy. While another call holds the lock, it may give the
  // count from before.
  [[nodiscard]] base::quantity::ImageTilePassTotal passes() const {
    return passes_.load(std::memory_order_acquire);
  }

  // Gives up its memory, under the lock. It then holds no memory and no
  // pass. Its product frame calls it once no device writes the film and no
  // partial film reads it any more.
  [[nodiscard]] FilmStorage Release() UMBRA_EXCLUDES(mutex_);

  // Takes `storage` as its memory, under the lock, when it holds no memory
  // yet: no device has handed a film over to it. Its first hand-over then
  // allocates nothing, unless the layout grows. A film that holds memory
  // keeps its own, and `storage` is freed. Either way the film holds no
  // pass it did not hold before.
  void Reuse(FilmStorage storage) UMBRA_EXCLUDES(mutex_);

 private:
  // Copies the passes of zone_passes_ into passes_, after each change of
  // zone_passes_.
  void Publish() UMBRA_REQUIRES(mutex_);

  // Held while the film is written or read.
  mutable std::mutex mutex_;
  // The film's means, as large as its layout's floats.
  std::vector<float> means_ UMBRA_GUARDED_BY(mutex_);
  // The passes the means average, in each zone.
  ZonePasses zone_passes_ UMBRA_GUARDED_BY(mutex_);
  // Where Add copies a film handed over, before Add folds it into means_.
  std::vector<float> added_ UMBRA_GUARDED_BY(mutex_);
  // The passes of zone_passes_, stored under the lock. See passes().
  std::atomic<base::quantity::ImageTilePassTotal> passes_;
  static_assert(
      std::atomic<base::quantity::ImageTilePassTotal>::is_always_lock_free);
};

// Merges `film`, laid out as `layout`, into the render buffers `into`.
// The buffers hold `merged` passes already. Each pixel folds as FoldFilm
// folds it. MergeFilm returns the passes it took in.
// - A film of no pass is left out, and MergeFilm returns 0.
// - With `merged` 0, the film is copied as it is.
// - When the film or the buffers' counts are too small for the count
//   plane, nothing is taken in.
// - A var whose buffer reaches past the film's end is left as it was.
// Host code, outside the hot path.
base::quantity::ImageTilePassTotal MergeFilm(
    const FilmView& film, base::quantity::ImageTilePassTotal merged,
    const FilmLayout& layout, const FilmBuffers& into);

// Merges `films`, the device films of a product, into the render buffers
// `into`. This makes a render node's partial film. The films are laid out as
// `layout`, and merge in their order. Each pixel's value becomes the mean of
// every sample the films hold of it, and its count the sum of their counts.
// Each film is emptied as it is merged (HostFilm::Take), so what a device
// handed over enters one merge only.
// - A film of no pass is left out.
// - The first film taken in is copied as it is. So one device gives its
//   own film bit for bit.
// - It returns the passes merged. When it merges none, the render buffers
//   are left as they were.
// - When `passes` is not null, the passes of every film taken in are added
//   to it. Each film's passes are read under its lock, with its means. So
//   they are exactly the passes merged.
// Host code, outside the hot path.
base::quantity::ImageTilePassTotal TakeFilms(
    std::span<HostFilm> films, const FilmLayout& layout,
    const FilmBuffers& into, ZonePasses* UMBRA_NULLABLE passes = nullptr);

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
