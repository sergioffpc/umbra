// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The device film that a device hands the host for each render product.
// This file says how a device hands its device film over, and how the host
// merges the device films into the render buffers
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). A
// device hands its film over after its last batch, or after a batch when a
// copy request asks. This file owns the theory of the merge.
// include/umbra/contract/film/film_layout.h owns the film in the device's
// memory and its running mean. include/umbra/contract/pass/pass_counter.h owns
// sample passes.
//
// The merge. Each sample counts for its own pixel only, with weight 1. The
// pixel filter is sampled rather than splatted (see
// include/umbra/render/backend/pixel/pixel_filter.h). So a pixel's value is the
// mean of its samples, whatever device drew them. Each device film holds the
// running mean of the samples it has rendered, and each pixel's count of
// samples (see include/umbra/contract/film/film_layout.h). Once the counter is
// exhausted, each device hands its film to the host. The host merges the films
// into the render buffers, pixel by pixel:
//
//   μ = Σᵢ nᵢ·μᵢ / Σᵢ nᵢ      n = Σᵢ nᵢ
//
// with μᵢ and nᵢ the pixel's mean and count in device film i, and μ and n
// the merged mean and count. The merged mean is the mean of all the pixel's
// samples. Each plane merges as its fold kind
// says (FoldPixels). A plane of means merges value by value. A plane of
// ranked entries merges pixel by pixel. The films merge in a fixed order,
// so films of the same passes give the same image. From run to run, the
// image matches up to rounding. Each device sizes its batches by the time
// it measures, and a running mean rounds by how its passes fall into
// batches.
//
// Swap and zero. On a render node of a distributed render, the device films
// go to the coordinator node as partial films, one every T
// (include/umbra/network/service/render_node.h). Each partial film holds the
// passes rendered since the one before. A copy of a film that keeps its passes
// would send them again in the next partial film. Subtracting the passes
// sent from a running mean would lose precision. So a render node's devices
// swap and zero instead:
//
// 1. A partial film falls due (FilmSchedule).
// 2. Each device hands its film over after the batch it renders. The device
//    restarts its film at zero passes. The running mean needs no clear for
//    that: UpdateMean with n = 0 gives the batch's own mean.
// 3. The host adds each hand-over to what it holds of the device, each
//    pixel weighted by its counts (HostFilm::Add).
// 4. The partial film takes what every device handed over, and empties it
//    (TakeFilms).
//
// Every pass thus reaches exactly one partial film, whole. Nothing is ever
// subtracted.
//
// From frame to frame. A host film is as large as the product's film: 48
// bytes per pixel is 398 MB at 4K. Allocating it and faulting its pages in
// costs more than the copy from a GPU that fills it. So as a product frame
// ends, its host films give their memory up (HostFilm::Release). The host
// films of the next frame of the product take it before their first
// hand-over (HostFilm::Reuse). include/umbra/contract/film/film_carry.h
// carries it between the two. The memory holds the floats of the frame
// before. They never reach the next frame: a film that takes the memory
// holds no pass, and its first hand-over writes every float it then holds.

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
// count is a float of a count plane (see
// include/umbra/contract/film/film_layout.h).
struct PixelCounts {
  // n: each pixel's samples in the film that receives the fold.
  std::span<const float> held;
  // m: each pixel's samples in the film being folded in.
  std::span<const float> added;
};

// Folds one plane of a film into the same plane of another film of the
// product. `plane` gives the plane's fold kind and channels. `held` holds
// the plane's values in one film, and `added` in the other. The result goes
// to `into`, which may be `held`.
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

// A film held in render buffers rather than in one array. A partial film
// is held this way. It holds each pixel's count, and one buffer per var of
// the layout's planes, in their order. The caller owns both, in host
// memory.
struct FilmBuffers {
  // The count plane: one float per pixel of the data window.
  std::span<float> counts;
  // The vars' buffers, each laid out as its plane.
  std::span<const product::FilmVar> vars;
};

// A film as the host reads it from a HostFilm. It holds each pixel's count
// and the running mean of every render var, laid out as the product's
// FilmLayout. It also holds the passes the means average.
struct FilmView {
  // The count plane, then the means, plane after plane (see
  // include/umbra/contract/film/film_layout.h).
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

// The host's copy of a device film. The device writes it from its own
// thread. The render pass, or a render node's films' thread, reads it. A GPU
// writes it through a device-to-host copy. A lock guards the copy. A device
// takes the lock once per copy of its film, outside the hot path. So a
// reader never sees half a copy. Its passes are read without the lock
// (passes()). One HostFilm serves one device for one render product.
class HostFilm {
 public:
  // Replaces what it holds with a film laid out as `layout`, which averages
  // the passes of `ranges`. `copy` writes the film. It is callable as
  // std::expected<void, base::core::Error>(std::span<float>). It receives a
  // span of the layout's floats, under the lock. When `copy` fails, the
  // HostFilm holds no pass, and Write returns the failure. Write allocates when
  // the film grows, on the device's thread.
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

  // Adds a film handed over to what it holds (swap and zero; see above).
  // The film is laid out as `layout`, and averages the passes of `ranges`.
  // `copy` writes it, as in Write. The HostFilm then holds one film of the
  // passes of both:
  // - each pixel's values fold as their plane's kind says, weighted by the
  //   pixel's counts in both films (FoldPixels);
  // - each pixel's count is the sum of both counts.
  // When `copy` fails, the HostFilm keeps what it held, and Add returns the
  // failure. Add allocates when the film grows, on the device's thread.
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

  // Reads as Read does, then holds no pass, under the same lock. The films
  // handed over so far are taken once. The next hand-over starts afresh.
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

  // The passes it holds, read without the lock, so it never waits for a
  // copy. While a call holds the lock, it gives the passes from before it.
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

// The hand-off: what a device's loop over its batches gives the host.
// - It tracks the passes the device film holds, batch after batch.
// - It copies the film into the HostFilm after a batch whenever a copy
//   request (CopyRequest) is new.
// - It copies the film after the last batch, when no copy holds that batch
//   already.
// On a render node, the frame has a FilmSchedule. There the hand-off asks
// the schedule after each batch. It hands the film over instead of copying
// it. The HostFilm adds the film (HostFilm::Add), and the device film
// restarts at zero passes. The passes after the last batch go to the host,
// unless a hand-over took them already. Every device that renders on this
// machine drives the hand-off the same way:
//
//   FilmHandOff hand_off(frame, layout, host);
//   passes.ForEachBatch(size, log, [&](PassBatch batch) {
//     hand_off.Rendering(batch);
//     render batch into the film, a running mean over hand_off.passes();
//     return hand_off.AfterBatch(batch, copy);
//   });
//   hand_off.AtTheEnd(copy);
//   on a failure: passes.Lose(hand_off.Lost());
//
// Here `copy` copies the device film into the span it receives. It is
// callable as std::expected<void, base::core::Error>(std::span<float>). Each
// copy carries the ranges of the passes it holds. So a copy taken at any moment
// says exactly which passes its means average.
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

  // The passes the device film holds, 0 when it holds none. While every
  // pass covers every pixel, this is the n of each pixel's running means.
  [[nodiscard]] base::quantity::PassCount passes() const {
    return held_.passes();
  }

  // Records that the device renders `batch` now, before AfterBatch records
  // it. A device that fails before AfterBatch returns loses the batch
  // (Lost).
  void Rendering(PassBatch batch) { rendering_ = batch; }

  // The passes the device has lost, once it fails. They are the passes it
  // took that no film the host holds has: those its device film holds, and
  // the batch it was rendering. Off the hot path: it allocates.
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

  // Hands the film over with `copy` as the device's feed is about to wait
  // for passes (FeedIdle). The passes the device rendered thus go while it
  // waits. It does so only on a render node, and only when the film holds a
  // pass since the last hand-over. Off a render node it does nothing: the
  // device film waits for the product's end.
  template <typename Copier>
  [[nodiscard]] std::expected<void, base::core::Error> BeforeWait(
      const Copier& copy) {
    if (frame_->partial_films == nullptr ||
        held_.passes() == base::quantity::PassCount()) {
      return {};
    }
    return HandOver(copy);
  }

  // Copies the film with `copy` once the device has rendered its last
  // batch. It copies nothing when the copy after the last batch holds the
  // film already. It copies nothing when the device took no pass, which
  // leaves the HostFilm with none. On a render node it hands the film over
  // instead, unless the film holds no pass since the last hand-over.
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
  // The ranges the hand-off has room for before the first batch, a fixed
  // few. A device alone on a fresh counter holds one range. A device that
  // shares the counter gains a range whenever another device takes passes
  // between two of its batches. A device that renders the gaps a resumed
  // checkpoint left gains one range per gap. The rest grow between batches,
  // as the film gains them.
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
// `into`. The films are laid out as `layout`, and merge in their order. The
// vars' buffers follow the order of the layout's planes. Each pixel's value
// becomes the mean of the films' means, weighted by their counts. That is
// the mean of every sample the films hold of the pixel. Each pixel's count
// becomes the sum of the films' counts.
//
// Each film is taken as it is merged (HostFilm::Take). With swap and zero,
// every film a device handed over since the last take enters one merge
// only. TakeFilms makes a render node's partial film.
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
