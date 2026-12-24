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
// include/umbra/contract/pass/pass_counter.h.
//
//   cpu0: device film ──▶ HostFilm ──┐
//                                    ├── merge ──▶ partial film
//   gpu0: device film ──▶ HostFilm ──┘
//
// The merge. Say that cpu0 took 1 sample of a pixel, of value 4, and gpu0 took
// 3, of mean 0. The mean of 4 and 0 is 2, which is wrong: it counts the one
// sample of cpu0 as much as the three of gpu0. So each mean counts as often as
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
#include <cstdint>
#include <expected>
#include <mutex>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/film_schedule.h"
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
  // The passes the means average. It is 0 when the device rendered no
  // pass, and the means are then meaningless.
  base::quantity::PassCount passes;
  // Which passes they are, `passes` passes in all. It is null for a film
  // read from elsewhere than a HostFilm, whose passes are not known one by
  // one.
  const PassRanges* UMBRA_NULLABLE ranges = nullptr;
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
  // the passes of `ranges`. `copy` writes the film. It is callable as
  // std::expected<void, base::core::Error>(std::span<float>), and receives
  // the layout's floats, under the lock. When `copy` fails, the HostFilm holds
  // no pass, and Write returns the failure. Write allocates when the film
  // grows.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> Write(
      const FilmLayout& layout, const PassRanges& ranges, const Copier& copy)
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    means_.resize(static_cast<std::size_t>(layout.floats.Value()));
    std::expected<void, base::core::Error> copied =
        copy(std::span<float>(means_));
    ranges_ = copied.has_value() ? ranges : PassRanges();
    Publish();
    return copied;
  }

  // Adds a film handed over to what it holds, for swap and zero.
  // The film is laid out as `layout`, and averages the passes of `ranges`.
  // `copy` writes it, as in Write. The HostFilm then holds one film of the
  // passes of both:
  // - each pixel's values fold as their plane's kind says, weighted by the
  //   pixel's counts in both films (FoldPixels);
  // - each pixel's count is the sum of both counts.
  // When `copy` fails, the HostFilm keeps what it held, and Add returns the
  // failure. Add allocates when the film grows.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> Add(
      const FilmLayout& layout, const PassRanges& ranges, const Copier& copy)
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    const bool holds = ranges_.passes() > base::quantity::PassCount();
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
    ranges_.Add(ranges);
    Publish();
    return copied;
  }

  // Calls `read`, callable as void(const FilmView&), on what it holds,
  // under the lock. The view and its ranges are valid during the call only.
  template <typename Reader>
  void Read(const Reader& read) const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{
        .means = means_,
        .passes = ranges_.passes(),
        .ranges = &ranges_,
    });
  }

  // Reads as Read does, then holds no pass, under the same lock. So nothing
  // handed over is taken twice.
  template <typename Reader>
  void Take(const Reader& read) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{
        .means = means_,
        .passes = ranges_.passes(),
        .ranges = &ranges_,
    });
    ranges_.Clear();
    Publish();
  }

  // How many passes it holds. It takes no lock, so it never waits for a copy.
  // While another call holds the lock, it may give the count from before.
  [[nodiscard]] base::quantity::PassCount passes() const {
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
  // Copies the passes of ranges_ into passes_, after each change of ranges_.
  void Publish() UMBRA_REQUIRES(mutex_);

  // Held while the film is written or read.
  mutable std::mutex mutex_;
  // The film's means, as large as its layout's floats.
  std::vector<float> means_ UMBRA_GUARDED_BY(mutex_);
  // The passes the means average.
  PassRanges ranges_ UMBRA_GUARDED_BY(mutex_);
  // Where Add copies a film handed over, before Add folds it into means_.
  std::vector<float> added_ UMBRA_GUARDED_BY(mutex_);
  // The passes of ranges_, stored under the lock. See passes().
  std::atomic<base::quantity::PassCount> passes_;
  static_assert(std::atomic<base::quantity::PassCount>::is_always_lock_free);
};

// Decides when a device gives its film to the host, and tracks the passes that
// the device film holds. CPU and GPU devices follow the same rules, so the
// rules are here once. The device gives its film after a batch, when the
// host has asked through a new CopyRequest, and after its last batch.
//
// - On a render node, the frame has a FilmSchedule. The hand-off tells it of
//   each batch, and gives the film by swap and zero. It also gives the film
//   before the device waits for passes.
// - Without a FilmSchedule, as in the tests and benchmarks of a device, the
//   hand-off copies the film (HostFilm::Write), and the device keeps it.
//
// A device drives the hand-off like this:
//
//   FilmHandOff hand_off(frame, layout, host);
//   passes.ForEachBatch(size, log, [&](PassBatch batch) {
//     hand_off.Rendering(batch);
//     render batch into the film, a running mean over hand_off.passes();
//     return hand_off.AfterBatch(batch, copy);
//   }, [&] { return hand_off.BeforeWait(copy); });
//   hand_off.AtTheEnd(copy);
//   on a failure: passes.Lose(hand_off.Lost());
//
// Here `copy` copies the device film into the span it receives, as in
// HostFilm::Write. Each copy goes with the ranges of the passes it holds.
class FilmHandOff {
 public:
  // Hands `host` the film of a product rendered with `frame` and laid out
  // as `layout`. All three outlive the hand-off. The hand-off makes room for
  // kStartRanges ranges, never for one per pass the frame asks for. One per
  // pass may be more than the machine's memory holds. The ranges grow in
  // AfterBatch, between two batches, as the film gains them
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  FilmHandOff(const product::FrameParameters& frame
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              const FilmLayout& layout UMBRA_LIFETIME_CAPTURE_BY_THIS,
              HostFilm& host UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(&frame), layout_(&layout), host_(&host) {
    held_.Reserve(kStartRanges);
  }

  // The passes the device film holds, 0 when it holds none. A pixel's own
  // count is lower when the device dropped some of its samples.
  [[nodiscard]] base::quantity::PassCount passes() const {
    return held_.passes();
  }

  // Records that the device renders `batch` now, before AfterBatch records
  // it. A device that fails before AfterBatch returns loses the batch
  // (Lost).
  void Rendering(PassBatch batch) { rendering_ = batch; }

  // The passes lost with a device that fails: those of its device film, and
  // of the batch it was rendering, less those the host has a copy of. Off the
  // hot path: it allocates.
  [[nodiscard]] LostPasses Lost() const {
    PassRanges taken = held_;
    taken.Add(rendering_);
    PassRanges kept;
    host_->Read([&kept](const FilmView& view) {
      if (view.ranges != nullptr) {
        kept = *view.ranges;
      }
    });
    LostPasses lost{.ranges = Without(taken, kept), .finished = {}};
    // The feed hears of a batch once it is rendered and handed off whole.
    // So it heard of every lost pass but those of the batch in flight.
    lost.finished =
        lost.ranges.passes() - Without(PassRanges{rendering_}, kept).passes();
    return lost;
  }

  // Records `batch`, just rendered into the device film:
  // 1. Counts the batch's passes.
  // 2. Asks the frame's FilmSchedule, if the frame has one.
  // 3. When a new copy request has been raised, copies the film with
  //    `copy`, or hands it over. The copy answers the request.
  // It runs between two batches, off the hot path. Counting a batch that
  // touches no range held may allocate.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> AfterBatch(
      PassBatch batch, const Copier& copy) {
    held_.Add(batch);
    if (frame_->partial_films != nullptr) {
      frame_->partial_films->AfterBatch();
    }
    const product::CopyRequestCount request = frame_->copies != nullptr
                                                  ? frame_->copies->generation()
                                                  : product::CopyRequestCount();
    const bool answers = request != served_;
    last_ = answers ? LastBatch::kCopied : LastBatch::kKept;
    if (last_ == LastBatch::kKept) {
      rendering_ = {};
      return {};
    }
    served_ = request;
    std::expected<void, base::core::Error> handed =
        frame_->partial_films != nullptr ? HandOver(copy)
                                         : host_->Write(*layout_, held_, copy);
    if (handed.has_value()) {
      rendering_ = {};
    }
    return handed;
  }

  // Hands the film over with `copy` when the device is about to wait for
  // passes (FeedIdle), so that its passes can go meanwhile. It does nothing
  // when the film holds no pass, or without a FilmSchedule.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> BeforeWait(
      const Copier& copy) {
    if (frame_->partial_films == nullptr ||
        held_.passes() == base::quantity::PassCount()) {
      return {};
    }
    return HandOver(copy);
  }

  // Gives the film to the host with `copy` once the device has rendered its
  // last batch. It does nothing when the film holds no pass, or when the host
  // has a copy that includes the last batch.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> AtTheEnd(
      const Copier& copy) {
    if (frame_->partial_films != nullptr) {
      return held_.passes() == base::quantity::PassCount()
                 ? std::expected<void, base::core::Error>()
                 : HandOver(copy);
    }
    if (last_ == LastBatch::kCopied ||
        held_.passes() == base::quantity::PassCount()) {
      return {};
    }
    last_ = LastBatch::kCopied;
    return host_->Write(*layout_, held_, copy);
  }

 private:
  // The ranges the hand-off has room for before the first batch. A device
  // alone on a fresh counter holds one range. It gains one whenever another
  // device takes passes between two of its batches, and one per gap that a
  // resumed checkpoint left.
  static constexpr RangeCount kStartRanges{16};

  // Hands the film over to the host with `copy`, and restarts it at zero
  // passes: swap and zero.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> HandOver(
      const Copier& copy) {
    std::expected<void, base::core::Error> added =
        host_->Add(*layout_, held_, copy);
    // A hand-over that failed leaves the passes in the device film alone,
    // and lost with it.
    if (!added.has_value()) {
      return added;
    }
    held_.Clear();
    if (frame_->partial_films != nullptr) {
      frame_->partial_films->AfterHandOver();
    }
    return added;
  }

  // What the device renders, how its film is laid out, and the host's
  // copy of the film.
  const product::FrameParameters* frame_;
  const FilmLayout* layout_;
  HostFilm* host_;
  // The passes the device film holds.
  PassRanges held_;
  // The batch the device renders, from Rendering until AfterBatch has
  // recorded it. Empty between two batches.
  PassBatch rendering_{};
  // The copy requests raised when the hand-off last answered.
  product::CopyRequestCount served_;
  // Whether the film after the latest batch is copied to the host.
  enum class LastBatch : std::uint8_t { kKept, kCopied };
  LastBatch last_ = LastBatch::kKept;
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
base::quantity::PassCount MergeFilm(const FilmView& film,
                                    base::quantity::PassCount merged,
                                    const FilmLayout& layout,
                                    const FilmBuffers& into);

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
// - When `ranges` is not null, the passes of every film taken in are added
//   to it. Each film's passes are read under its lock, with its means. So
//   they are exactly the passes merged.
// Host code, outside the hot path.
base::quantity::PassCount TakeFilms(
    std::span<HostFilm> films, const FilmLayout& layout,
    const FilmBuffers& into, PassRanges* UMBRA_NULLABLE ranges = nullptr);

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
