// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film a device hands the host for each render product, how it hands
// it over, after its last batch or after a batch when a copy request asks,
// and the merge of the devices' films into the render buffers
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file owns the theory of the merge; see include/umbra/device/film.h for
// the film in the device's memory and its running mean, and
// include/umbra/device/pass_counter.h for sample passes.
//
// Each sample counts for its own pixel only, with weight 1, since the pixel
// filter is sampled rather than splatted (see
// include/umbra/device/pixel_filter.h). So a pixel's value is the mean of
// its samples, whatever device drew them, and each device's film holds the
// running mean of the samples it has rendered, with its count of passes (see
// include/umbra/device/film.h). Once the counter is exhausted, each device
// hands its film to the host, and the render pass merges the films into the
// render buffers: each value the mean of the devices' means weighted by
// their counts, which is the mean of all the samples. It merges them in a
// fixed order, so the same counts give the same image; one device gives the
// same image bit for bit from run to run. A display, when there is one, asks
// the devices for copies of their films every few hundred milliseconds, as
// a checkpoint does (CopyRequest), and shows the merge of those copies while
// the passes go.
//
// On a render node of a distributed render, the devices' films go to the
// coordinator as partial films, each of the passes rendered since the one
// before, every T (include/umbra/remote/render_node.h). A copy of a film
// that keeps its passes would send them again in the next one, and
// subtracting the passes sent from a running mean would lose precision, so
// a render node's devices swap and zero instead: when a partial film is
// due (FilmSchedule), each device hands its film over after the batch it
// renders and restarts its film at zero passes, which the running mean
// needs no clear for (UpdateMean with n = 0 is the batch's own mean). The
// host adds each hand-over to what it holds of the device, weighted by
// their passes (HostFilm::Add), and the partial film takes what every
// device handed over and empties it (TakeFilms): every pass reaches
// exactly one partial film, whole, and nothing is ever subtracted.

#ifndef UMBRA_DEVICE_HOST_FILM_H_
#define UMBRA_DEVICE_HOST_FILM_H_

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <span>
#include <vector>

#include "umbra/core/bell.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// Who raises a copy request (CopyRequest).
enum class CopyAsker : std::uint8_t {
  // A display, every few hundred milliseconds, to show the films while the
  // passes go.
  kDisplay,
  // A periodic checkpoint, every interval, to keep the passes rendered so
  // far (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
  kCheckpoint,
  // A render node, when a partial film is due, which its devices answer by
  // handing their films over (FilmSchedule).
  kPartialFilm,
};

// How the host asks the devices for copies of their films while they render
// a product, as a display does every few hundred milliseconds and a periodic
// checkpoint does (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md): it
// raises the request, and each device copies its film to the host after the
// batch it is rendering, stamping the copy with the request it answers,
// then rings the bell the host waits on, if any (include/umbra/core/bell.h).
// A copy answers every request raised before it, whoever raised them. The
// devices never wait for the host, and the host never stops them: a request
// costs each device one copy of its film, between two batches, and a device
// that nothing asks copies its film only after its last batch. A request
// says who raised it, for a device whose copy costs more than a copy in
// memory: the workers of a distributed render, whose films cross the
// network, answer a checkpoint's requests only (checkpoint_generation;
// include/umbra/remote/workers.h).
class CopyRequest {
 public:
  // A request no bell hears answered: its host does not wait for the
  // copies.
  CopyRequest() = default;
  // A request whose answers ring `answers`, which outlives it.
  explicit CopyRequest(
      core::Bell* UMBRA_NULLABLE answers UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : answers_(answers) {}

  // Asks for a copy of every film, for `asker`, and gives the request's
  // number, which the copies that answer it carry: 1 for the first.
  std::uint64_t Raise(CopyAsker asker) {
    const std::uint64_t number =
        generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (asker == CopyAsker::kCheckpoint) {
      // The largest number a checkpoint raised: a display may raise between
      // two raises of a checkpoint's, from another thread.
      std::uint64_t seen = checkpoint_.load(std::memory_order_acquire);
      while (seen < number && !checkpoint_.compare_exchange_weak(
                                  seen, number, std::memory_order_acq_rel)) {
      }
    }
    return number;
  }

  // The number of the last request raised: 0 before the first. A device
  // reads it once per batch.
  [[nodiscard]] std::uint64_t generation() const [[clang::nonblocking]] {
    return generation_.load(std::memory_order_acquire);
  }

  // A device has answered the requests raised so far: it has copied its
  // film for the last, or its render has returned, and it copies nothing
  // more. Rings the bell, if any, without a lock, so the device never
  // waits.
  void Answered() const {
    if (answers_ != nullptr) {
      answers_->Ring();
    }
  }

  // The number of the last request a checkpoint raised: 0 before the first.
  // A copy stamped with it answers that request, and every request raised
  // before it.
  [[nodiscard]] std::uint64_t checkpoint_generation() const {
    return checkpoint_.load(std::memory_order_acquire);
  }

 private:
  // See generation().
  std::atomic<std::uint64_t> generation_{0};
  // What the answers ring; null for none.
  core::Bell* UMBRA_NULLABLE answers_ = nullptr;
  // See checkpoint_generation().
  std::atomic<std::uint64_t> checkpoint_{0};
};

// What tells a render node's devices when a partial film of the product
// they render is due (see above), through FrameParameters::partial_films:
// each device asks it after each batch, before it reads the copy request,
// and it raises the request when a film is due. So the device that finds a
// film due hands its film over after that very batch, and the others after
// the batch each renders then. Each device tells it, too, once it has
// handed its film over, so that the film can go. Called from the devices'
// threads, between two batches, off the hot path.
class FilmSchedule {
 public:
  FilmSchedule() = default;
  FilmSchedule(const FilmSchedule&) = delete;
  FilmSchedule& operator=(const FilmSchedule&) = delete;
  FilmSchedule(FilmSchedule&&) = delete;
  FilmSchedule& operator=(FilmSchedule&&) = delete;
  virtual ~FilmSchedule() = default;

  // A device has rendered a batch into its film: raises the copy request
  // of the frame when a partial film is due.
  virtual void AfterBatch() = 0;

  // A device has handed its film over, and restarted it at zero passes.
  virtual void AfterHandOver() = 0;
};

// A film as the host reads it, from a HostFilm: the running mean of every
// render var, laid out as the product's FilmLayout, and the passes they
// average.
struct FilmView {
  // The means, plane after plane (see include/umbra/device/film.h).
  std::span<const float> means;
  // The passes they average; 0 when the device rendered none, and its
  // means are then meaningless.
  std::uint64_t passes = 0;
  // Which passes they are: `passes` passes in all. Null for a film read
  // from elsewhere than a HostFilm, whose passes are not known one by one.
  const PassRanges* UMBRA_NULLABLE ranges = nullptr;
};

// A device's film in host memory, which the device writes from its own
// thread and the render pass, or the display's thread, reads: a GPU's
// through a device-to-host copy. A lock guards it, which a device takes
// once per copy of its film, outside the hot path, so a reader never sees
// half a copy. One serves one device for one render product.
class HostFilm {
 public:
  // Replaces what it holds with a film of `floats` floats averaging the
  // passes of `ranges`, which `copy`, callable as
  // std::expected<void, core::Error>(std::span<float>), writes into the
  // span of `floats` floats it is given, under the lock, as the answer to
  // copy request `request` (CopyRequest), 0 for none. When `copy` fails it
  // holds no pass, and the failure is returned. It allocates when it
  // grows, on the device's thread.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> Write(
      std::uint64_t floats, const PassRanges& ranges, const Copier& copy,
      std::uint64_t request = 0) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    means_.resize(static_cast<std::size_t>(floats));
    std::expected<void, core::Error> copied = copy(std::span<float>(means_));
    ranges_ = copied.has_value() ? ranges : PassRanges();
    request_ = std::max(request_, request);
    return copied;
  }

  // Adds to what it holds a film handed over (swap and zero; see above) of
  // `floats` floats averaging the passes of `ranges`, which `copy` writes
  // as Write's does, as the answer to copy request `request`: it then
  // holds one film of both their passes, each value the mean of both
  // weighted by their passes. When `copy` fails it keeps what it held, and
  // the failure is returned. It allocates when it grows, on the device's
  // thread.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> Add(std::uint64_t floats,
                                                     const PassRanges& ranges,
                                                     const Copier& copy,
                                                     std::uint64_t request = 0)
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    request_ = std::max(request_, request);
    const bool holds = ranges_.passes() > 0;
    std::vector<float>& into = holds ? added_ : means_;
    into.resize(static_cast<std::size_t>(floats));
    std::expected<void, core::Error> copied = copy(std::span<float>(into));
    if (!copied.has_value()) {
      return copied;
    }
    if (holds) {
      AddMeans(means_, ranges_.passes(), added_, ranges.passes());
    }
    ranges_.Add(ranges);
    return copied;
  }

  // Has `read`, callable as void(const FilmView&), read what it holds,
  // under the lock: the view, its ranges included, is valid during the
  // call only.
  template <typename Reader>
  void Read(const Reader& read) const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{
        .means = means_,
        .passes = ranges_.passes(),
        .ranges = &ranges_,
    });
  }

  // As Read, then holds no pass, under the same lock: the films handed
  // over so far are taken, once, and the next hand-over starts afresh.
  template <typename Reader>
  void Take(const Reader& read) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    read(FilmView{
        .means = means_,
        .passes = ranges_.passes(),
        .ranges = &ranges_,
    });
    ranges_.Clear();
  }

  // The last copy request a copy answered; 0 before one did.
  [[nodiscard]] std::uint64_t request() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return request_;
  }

 private:
  // Held while the film is written or read.
  mutable std::mutex mutex_;
  // The film's means, as large as its layout's floats.
  std::vector<float> means_ UMBRA_GUARDED_BY(mutex_);
  // The passes they average.
  PassRanges ranges_ UMBRA_GUARDED_BY(mutex_);
  // See request().
  std::uint64_t request_ UMBRA_GUARDED_BY(mutex_) = 0;
  // Where Add copies a film handed over before it adds it to means_.
  std::vector<float> added_ UMBRA_GUARDED_BY(mutex_);

  // Takes `added`, the means of `passes` passes, into `means`, those of
  // `held`: the running mean of include/umbra/device/film.h, as a batch.
  static void AddMeans(std::span<float> means, std::uint64_t held,
                       std::span<const float> added, std::uint64_t passes);
};

// What a device's loop over its batches hands the host: it keeps the
// passes the device's film holds, batch after batch, and copies the film
// into the HostFilm after a batch whenever a copy request (CopyRequest) is
// new, and after the last batch when no copy holds it yet. On a render
// node, whose frame has a FilmSchedule, it asks the schedule after each
// batch, and hands the film over instead of copying it: the HostFilm adds
// it (HostFilm::Add), and the device's film restarts at zero passes, so
// the passes after the last batch go to the host unless a hand-over took
// them already. Every device that renders on this machine drives it the
// same way:
//
//   FilmHandOff hand_off(frame, host);
//   passes.ForEachBatch(size, log, [&](PassBatch batch) {
//     render batch into the film, a running mean over hand_off.passes();
//     return hand_off.AfterBatch(batch, floats, copy);
//   });
//   hand_off.AtTheEnd(floats, copy);
//
// where `copy`, callable as std::expected<void, core::Error>(std::span<
// float>), copies the device's film into the span it is given. Each copy
// carries the ranges of the passes it holds, so a copy taken at any moment
// says exactly which passes its means average.
class FilmHandOff {
 public:
  // Hands `host`, which outlives it, the film of a product rendered with
  // `frame`, which outlives it too. It makes room for kStartRanges ranges,
  // never for one per pass the frame asks for, which may be more than the
  // machine's memory holds: the ranges grow in AfterBatch, between two
  // batches, as the film gains them
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  FilmHandOff(const FrameParameters& frame UMBRA_LIFETIME_CAPTURE_BY_THIS,
              HostFilm& host UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(&frame), host_(&host) {
    held_.Reserve(kStartRanges);
  }

  // The passes the device's film holds: n of its running means.
  [[nodiscard]] std::uint64_t passes() const { return held_.passes(); }
  // Which passes they are.
  [[nodiscard]] const PassRanges& ranges() const UMBRA_LIFETIMEBOUND {
    return held_;
  }

  // `batch` has been rendered into the device's film, of `floats` floats:
  // counts its passes, asks the frame's FilmSchedule, if any, and copies
  // the film with `copy`, or hands it over, when a new copy request has
  // been raised, which the copy then answers (CopyRequest::Answered).
  // Between two batches, off the hot path: counting a batch that touches
  // no range held may allocate.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> AfterBatch(
      PassBatch batch, std::uint64_t floats, const Copier& copy) {
    held_.Add(batch);
    if (frame_->partial_films != nullptr) {
      frame_->partial_films->AfterBatch();
    }
    const std::uint64_t request =
        frame_->copies != nullptr ? frame_->copies->generation() : 0;
    const bool answers = request != served_;
    last_ = answers ? LastBatch::kCopied : LastBatch::kKept;
    if (last_ == LastBatch::kKept) {
      return {};
    }
    served_ = request;
    std::expected<void, core::Error> written =
        frame_->partial_films != nullptr
            ? HandOver(floats, copy, request)
            : host_->Write(floats, held_, copy, request);
    // After the copy, which the host reads once the bell has rung.
    if (answers && frame_->copies != nullptr) {
      frame_->copies->Answered();
    }
    return written;
  }

  // The device's feed is about to wait for passes (FeedIdle): on a render
  // node, hands its film over with `copy` now, unless it holds no pass
  // since the last hand-over, so that the passes it rendered go while it
  // waits. Nothing elsewhere: a local film waits for the product's end.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> BeforeWait(
      std::uint64_t floats, const Copier& copy) {
    if (frame_->partial_films == nullptr || held_.passes() == 0) {
      return {};
    }
    return HandOver(floats, copy, served_);
  }

  // The device has rendered its last batch: copies the film with `copy`,
  // unless the copy after the last batch holds it already, or the device
  // took no pass, which leaves the HostFilm with none; hands it over
  // instead on a render node, unless it holds no pass since the last
  // hand-over.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> AtTheEnd(std::uint64_t floats,
                                                          const Copier& copy) {
    if (frame_->partial_films != nullptr) {
      return held_.passes() == 0 ? std::expected<void, core::Error>()
                                 : HandOver(floats, copy, served_);
    }
    if (last_ == LastBatch::kCopied || held_.passes() == 0) {
      return {};
    }
    last_ = LastBatch::kCopied;
    return host_->Write(floats, held_, copy, served_);
  }

 private:
  // The ranges it has room for before the first batch, a fixed few: a
  // device alone on a fresh counter holds one, but one that shares it gains
  // a range whenever another took passes between two of its batches, and
  // one that renders the gaps a resumed checkpoint left gains one per gap,
  // so the rest grow, between batches, as the film gains them.
  static constexpr std::size_t kStartRanges = 16;

  // Hands the film over to the host, with `copy`, as the answer to
  // `request`, and restarts it at zero passes: swap and zero.
  template <typename Copier>
  [[nodiscard]] std::expected<void, core::Error> HandOver(
      std::uint64_t floats, const Copier& copy, std::uint64_t request) {
    std::expected<void, core::Error> added =
        host_->Add(floats, held_, copy, request);
    held_.Clear();
    if (added.has_value() && frame_->partial_films != nullptr) {
      frame_->partial_films->AfterHandOver();
    }
    return added;
  }

  // What the device renders, and the host's film.
  const FrameParameters* frame_;
  HostFilm* host_;
  // The passes the device's film holds.
  PassRanges held_;
  // The last copy request answered.
  std::uint64_t served_ = 0;
  // Whether the film after the last batch was copied to the host.
  enum class LastBatch : std::uint8_t { kKept, kCopied };
  LastBatch last_ = LastBatch::kKept;
};

// Takes `film`, laid out as `layout`, into the render buffers of `vars`,
// which hold the mean of `merged` passes, as a batch of its passes taken
// into a running mean (see include/umbra/device/film.h), and returns the
// passes it took in: none for a film of no pass, which is left out, and
// with `merged` 0 the film is copied as it is. A plane the film or the
// buffer is too small for is left as it was. Host code, outside the hot
// path.
std::uint64_t MergeFilm(const FilmView& film, std::uint64_t merged,
                        const FilmLayout& layout,
                        std::span<const FilmVar> vars);

// The means of `first` and `second`, two films of one product, as one film
// of both their passes, as a device that rendered the product twice holds
// it: each value the mean of theirs weighted by their passes, as MergeFilm
// takes a film into a render buffer. A film of no pass weighs nothing, and
// its means may be empty. Host code, outside the hot path.
[[nodiscard]] std::vector<float> CombineFilms(const FilmView& first,
                                              const FilmView& second);

// Takes `again`, a device's film of more passes of the product of `film`,
// into `film`, as one film of both their passes (CombineFilms); a film
// `again` of no pass leaves it as it was. Fails as HostFilm::Write. Host
// code, outside the hot path.
[[nodiscard]] std::expected<void, core::Error> AddFilm(HostFilm& film,
                                                       const HostFilm& again);

// Merges `films`, the devices' films of a product laid out as `layout`, in
// their order, into the render buffers of `vars`, in the order of the
// layout's planes: each value the mean of the films' means weighted by
// their passes, which is the mean of every sample they hold. A film of no
// pass is left out, and the first film taken in is copied as it is, so one
// device gives its own film bit for bit. Returns the passes merged; when
// none, the render buffers are left as they were. When `ranges` is not
// null, the passes of every film taken in are added to it, each read under
// the film's lock with its means, so they are exactly the passes merged.
// Host code, outside the hot path.
std::uint64_t MergeFilms(std::span<const HostFilm> films,
                         const FilmLayout& layout,
                         std::span<const FilmVar> vars,
                         PassRanges* UMBRA_NULLABLE ranges = nullptr);

// As MergeFilms, but takes each film as it merges it (HostFilm::Take): the
// films the devices handed over since the last take, swap and zero, each
// taken into the merge once. It is what makes a render node's partial
// film. When none holds a pass, it returns 0 and the render buffers are
// left as they were. Host code, outside the hot path.
std::uint64_t TakeFilms(std::span<HostFilm> films, const FilmLayout& layout,
                        std::span<const FilmVar> vars,
                        PassRanges* UMBRA_NULLABLE ranges = nullptr);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_HOST_FILM_H_
