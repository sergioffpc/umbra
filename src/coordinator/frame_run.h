// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One frame of a run, as the coordinator hands out its passes and folds
// its partial films: steps 4 to 4c of coordinator.cc. What a pass, a
// block, a partial film and T are, and why the fold of the partial films
// is the image of every pass rendered, is in
// include/umbra/coordinator/coordinator.h.
//
// The frame runs in rounds on the coordinator's thread, each acting on at
// most one event among the render nodes (members.h): a render node that
// joins, one lost, or a message of one in the run. A block request is
// answered from the oldest product with passes to hand out, returned
// passes first, a block sized by the render node's rate on the product and
// its T (include/umbra/coordinator/film_interval.h). A film due is let go
// one at a time per product (include/umbra/coordinator/film_fold.h), once
// the frame before's write has freed the product's films (frame_write.h),
// and folds chunk by chunk as it arrives. A render node lost, or that
// leaves, returns the passes it held. The frame ends once every product
// holds every pass, as the run is asked to stop, or once it has no render
// node left without a cluster.

#ifndef UMBRA_COORDINATOR_FRAME_RUN_H_
#define UMBRA_COORDINATOR_FRAME_RUN_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "checkpoints.h"
#include "film_display.h"
#include "frame_write.h"
#include "members.h"
#include "product_film.h"
#include "umbra/cluster/connection.h"
#include "umbra/coordinator/cancel_confirmation.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/film_fold.h"
#include "umbra/coordinator/film_interval.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/display.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The rate of each render node on each product, in passes per second, by
// the render node's number and the product's index in the RenderSettings'
// order: kept from frame to frame, so that a product frame starts from
// the rate of the same product at the frame before.
using Rates = std::map<std::pair<std::uint32_t, std::uint32_t>, double>;

// What sizes the render nodes' blocks: their rates, and the clock that
// times their films; each render node's T is its own (Member).
struct Pace {
  // Kept from frame to frame.
  Rates rates;
  // Outlives the run.
  const remote::Clock* clock;
};

// What was wrong with a message of an accepted render node, which loses
// that render node and not the run (see Losses and leaving in
// include/umbra/coordinator/coordinator.h): the reason its loss gives.
using Fault = std::string;

// The figures the render nodes sent, by frame and render node, until the
// frame's report takes them.
class FrameBook {
 public:
  // Keeps `figures`, of render node `number`.
  void Keep(std::uint32_t number, remote::RenderNodeFigures figures) {
    const std::uint32_t frame = figures.frame;
    figures_.insert_or_assign({frame, number}, std::move(figures));
  }

  // Whether render node `number` has sent its figures of frame `frame`.
  [[nodiscard]] bool Has(std::uint32_t frame, std::uint32_t number) const {
    return figures_.contains({frame, number});
  }

  // The figures of frame `frame` of render node `number`, which it keeps
  // no more; none when it sent none.
  [[nodiscard]] std::optional<remote::RenderNodeFigures> Take(
      std::uint32_t frame, std::uint32_t number) {
    const auto found = figures_.find({frame, number});
    if (found == figures_.end()) {
      return std::nullopt;
    }
    remote::RenderNodeFigures figures = std::move(found->second);
    figures_.erase(found);
    return figures;
  }

 private:
  std::map<std::pair<std::uint32_t, std::uint32_t>, remote::RenderNodeFigures>
      figures_;
};

// What the run does between two rounds of a frame's loop: reports the frame
// before, once it is over. Fails when that frame could not be written, with
// the write's error.
using Settle = std::function<std::expected<void, core::Error>()>;

// What a frame shares with its run: the two films of each product, by
// index, reserved for the run, which of them the frame before's write
// still holds, what sizes the blocks from frame to frame, whether render
// nodes may join from a cluster, which the run then waits for once it has
// none, and whether the one it counts on without a cluster may still join,
// what asks the run to stop, if anything, and what confirms its
// cancel, its checkpoints, if any,
// where the render nodes' figures go, and what the run does between two
// rounds.
struct FrameShares {
  std::vector<FilmFold>* folds;
  const FilmRelease* previous;
  Pace* pace;
  Cluster cluster;
  const RenderNodeAwaited* awaited;
  render::RunControl* UMBRA_NULLABLE control;
  CancelConfirmation* confirmation;
  Checkpoints* UMBRA_NULLABLE checkpoints;
  FrameBook* book;
  const Settle* settle;
};

// How a frame's hand-out ended, when it did not fail.
enum class FrameEnd : std::uint8_t {
  // Every product holds every pass: the frame can be written.
  kRendered,
  // The run was asked to suspend, and every render node has left, or is
  // lost, its films folded.
  kSuspended,
  // The run was asked to cancel.
  kCancelled,
  // The last render node was lost, or left, without a cluster to wait on:
  // the run fails, as FrameRun::abandoned() says.
  kAbandoned,
};

// Whether a render node gone from the run was lost, or left.
enum class Loss : std::uint8_t { kLost, kLeft };

// One frame of the run, as the coordinator hands it out and folds it.
class FrameRun {
 public:
  // Frame `frame` of `films`, announced as `announced`, rendered by the
  // render nodes of `members`, its products' films given from `shares`'
  // folds as each is freed, its blocks sized by, and its rates measured
  // into, `shares`' pace, shown on `display`, if any; all outlive it.
  // NOLINTNEXTLINE(readability-function-size): the frame's inputs, each its
  // own.
  FrameRun(
      const remote::FrameAnnouncement& announced UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<std::unique_ptr<ProductFilm>>& films
          UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const FrameShares& shares,
      render::Display* UMBRA_NULLABLE display UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(announced.frame),
        announced_(&announced),
        members_(&members),
        films_(&films),
        folds_(shares.folds),
        previous_(shares.previous),
        pace_(shares.pace),
        cluster_(shares.cluster),
        awaited_(shares.awaited),
        control_(shares.control),
        confirmation_(shares.confirmation),
        checkpoints_(shares.checkpoints),
        book_(shares.book),
        settle_(shares.settle),
        display_(display) {}

  // Hands out and folds the frame's passes until every product holds
  // every pass, showing them meanwhile, and announcing the frame to each
  // render node that joins, and writing the periodic checkpoint when it is
  // due; or until the run is asked to stop, or has no render node left
  // without a cluster.
  [[nodiscard]] std::expected<FrameEnd, core::Error> Run();

  // Why the run has no render node left, once it is abandoned
  // (FrameEnd::kAbandoned): kUnavailable, naming the last render node.
  [[nodiscard]] const std::optional<core::Error>& abandoned() const
      UMBRA_LIFETIMEBOUND {
    return abandoned_;
  }

  // The render nodes that took part in the frame, in the order they
  // joined, with what the coordinator measured of each, once the frame has
  // run: their figures are the report's to add.
  [[nodiscard]] std::vector<RenderNodeFrame> Result();

 private:
  // Whether a render node's measures of the frame are still being taken.
  enum class Open : std::uint8_t { kNo, kYes };

  // What the coordinator measures of a render node over the frame.
  struct Taking {
    // Its connection's received bytes and link as the frame started for it.
    std::uint64_t received = 0;
    std::optional<cluster::LinkFigures> link;
    // The measures so far, and the passes and times its rate is of.
    NodeMeasures measures;
    std::uint64_t rated_passes = 0;
    double rated_seconds = 0.0;
    // The T of the blocks handed to it, in seconds, summed, and those
    // blocks; the costs of its films folded and of their folds, in seconds,
    // summed, and those films.
    double interval_seconds = 0.0;
    std::uint64_t blocks = 0;
    double film_seconds = 0.0;
    double fold_seconds = 0.0;
    std::uint64_t films_timed = 0;
    // Whether it is still measured, and whether it was lost or left, and
    // why, once it went.
    Open open = Open::kYes;
    Loss loss = Loss::kLost;
    std::string gone;
  };

  // Starts measuring each render node in the run over the frame.
  void StartTakingLive();

  // One round of Run: does what the run does between two rounds, starts
  // what it can, ends the frame when it is done
  // or stops, and acts on the next event among the render nodes. Gives how
  // the frame ended, when it did; none while it goes on.
  [[nodiscard]] std::expected<std::optional<FrameEnd>, core::Error> Round();

  // Fails with kResourceExhausted, naming the frame, once every live render
  // node has committed it with no device that fits (a fit of 0; one not
  // known yet is none); not while one joins, which may fit it, nor while the
  // run stops, its render nodes leaving.
  [[nodiscard]] std::expected<void, core::Error> CheckSomeDeviceFits() const;

  // Begins a round: does what the run does between two rounds, moves the
  // display and the progress lines on, and starts the films freed; fails as
  // those do.
  [[nodiscard]] std::expected<void, core::Error> BeginRound();

  // Acts on the next event among the render nodes, waiting a moment for
  // one; fails as Members::Next does.
  [[nodiscard]] std::expected<void, core::Error> Listen();

  // Acts on what the run was asked: takes the interrupts counted since
  // the last round, which may confirm a cancel
  // (include/umbra/coordinator/cancel_confirmation.h); a cancel ends the
  // frame at once; a suspend, the first time, asks every render node to
  // stop (kStop), and ends the frame once none is left, every film it sent
  // folded. None while the frame goes on.
  [[nodiscard]] std::optional<FrameEnd> Stop();

  // Starts suspending the run: no block goes out from now on, the
  // requests that waited are dropped, and every render node is asked to
  // stop (kStop).
  void StartSuspending();

  // Abandons the run when it waits for a render node that will never
  // come: without a cluster, with none in the run and none joining it, the
  // one it counts on is gone (RunRequest::awaited). A render node that
  // ends before it joins closes no connection the coordinator holds, so
  // nothing else tells it.
  void AbandonIfTheAwaitedIsGone();

  // Whether the run has been asked to stop, suspended or cancelled.
  [[nodiscard]] bool IsStopping() const;

  // Writes the periodic checkpoint, when it is due, from the frame's
  // films, read between two folds: only once the frame before is written
  // whole, so that the checkpoint holds every frame not in its files.
  void CheckpointIfDue();

  // Starts measuring `member` over the frame, unless it is already.
  void StartTaking(const Member& member);

  // Stops measuring `member`, `taking`'s: what crossed its connection
  // since the frame started for it.
  static void StopTaking(const Member& member, Taking& taking);

  // The devices that fit the frame on `member`, as its kCommitted said;
  // none when it did not commit it.
  [[nodiscard]] std::optional<std::uint32_t> FitOf(const Member& member) const;

  // The measures of `member` over the frame, started if they were not.
  [[nodiscard]] Taking& TakingOf(const Member& member);

  // Acts on `event`: announces the frame to a render node that joined, acts
  // on an accepted one's message, and returns the passes of one lost, or
  // of one whose message is at fault, warning of it.
  void Handle(const MemberEvent& event);

  // `member` is lost, as `why` says: warns of it, and has it gone.
  void Lose(Member& member, std::string_view why);

  // Announces the frame to `member`, which has just joined: it syncs it
  // straight from its load.
  void Announce(Member& member) const;

  // Starts the films of each product whose films the frame before's write
  // has freed, on the product's two films, then answers the films that
  // waited for them. Fails with kInternal for a product the reservation
  // did not see, and as FilmFold::Start does for a frame larger than it
  // reserved.
  [[nodiscard]] std::expected<void, core::Error> StartFree();

  // Has `film`, whose films have just started, hold the film of the
  // checkpoint it resumes from, if any, shown on the display when it is
  // the product frame shown, and ends it when that holds every pass.
  // Fails with kInternal when the checkpoint's film does not fit.
  [[nodiscard]] std::expected<void, core::Error> Resumed(ProductFilm& film);

  // Answers the films ready that waited for their products' films, now
  // started; those whose films are not yet wait on.
  void AnswerWaiting();

  // Acts on one message of `member`; fails with what was wrong with it.
  [[nodiscard]] std::expected<void, Fault> Act(
      Member& member, const cluster::Received& received);

  // Keeps `member`'s commit of the frame, each device's fit, and logs it;
  // the first commit of the frame that carries its products' views gives
  // them to the products, for their files. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Committed(
      Member& member, std::span<const std::byte> payload);

  // Gives each product of the frame its view, from `views`, a render
  // node's of the frame, once: every render node's sync evaluates the same
  // cameras of the same stage. Views of another count of products are not
  // the frame's, and are left.
  void View(const std::vector<remote::ProductView>& views);

  // Keeps `member`'s figures of a frame, for the frame's report. Fails
  // when they do not decode.
  [[nodiscard]] std::expected<void, Fault> Figures(
      const Member& member, std::span<const std::byte> payload);

  // `member` leaves the run, its films sent: a warning when a failure made
  // it leave, a line at info otherwise; the passes it held return. The
  // figures of a clean leave are kept for the frame's report. Fails when
  // its leave does not decode.
  [[nodiscard]] std::expected<void, Fault> Left(
      Member& member, std::span<const std::byte> payload);

  // `member` is gone, lost or left, as `why` says: it is removed from the
  // run, every pass it held of the frame returns, to be handed out again
  // first, its film arriving, if any, is discarded, the next film waiting
  // for its product's films is let go, and its unsent passes count no more
  // in the progress. Without a render node left, the run waits for one
  // with a cluster, and the frame is abandoned without; a run suspending
  // waits for none.
  void Gone(Member& member, std::string_view why, Loss loss);

  // Has every pass `member`, gone, held of each product frame return, drops
  // its film arriving, if any, lets the next film waiting go, takes its
  // unsent passes off the progress, and forgets what it waited for; gives
  // the passes that returned.
  [[nodiscard]] std::uint64_t ReturnHeld(const Member& member);

  // Answers `member`'s block request, unless it is of another frame, which
  // waits for its own: see Serve. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Answer(
      Member& member, std::span<const std::byte> payload);

  // Answers a block request of `member` with passes of the oldest product
  // that has passes to hand out, returned passes first, as many as
  // BlockSize gives: a product whose passes are all handed out, but not
  // yet folded, holds up no request, and the render node's devices move
  // on to the next, to come back to it if passes of it return. A product
  // folded whole that `member` was not told of, as it joined after it
  // ended, is told first (an empty block). When no product has passes to
  // hand out, the request waits: for passes returned by a render node
  // lost or leaving, or for the next frame. A run asked to stop answers
  // none, from the moment it is asked.
  void Serve(Member& member);

  // Tells `member` of each product of the frame ended that it was not told
  // of, as it joined after the end went to every render node.
  void TellEnded(Member& member);

  // Hands `member` a block of the oldest product with passes to hand out;
  // gives that product's film, null when none has passes.
  ProductFilm* UMBRA_NULLABLE HandBlock(Member& member);

  // Tells `member` that `film`'s product frame has no pass left: an empty
  // block of it, which ends its feed there.
  void SendEnd(Member& member, const ProductFilm& film);

  // Serves the requests that waited, in the order they came; those it
  // cannot answer wait on.
  void AnswerWaitingRequests();

  // The passes `member` renders in its T at its rate on `film`'s product, at
  // least 1; without a rate, one per device that fit the frame, as its
  // kCommitted says, or per device before it says. The ledger cuts it to
  // the passes left.
  [[nodiscard]] std::uint32_t BlockSize(const Member& member,
                                        const ProductFilm& film) const;

  // Hands `passes` of `film`'s product frame to `member`, with its T,
  // which the frame's measures of it count. The render node's first block
  // of it starts the measure of its rate.
  void Hand(Member& member, ProductFilm& film, device::PassBatch passes);

  // Counts `interval`, the T of a block handed, into `taking`'s: its mean
  // T, and the T held at the longest whose budget asked most, if it was.
  static void CountInterval(Taking& taking, const FilmInterval& interval);

  // Keeps `interval` as the frame's T held at the longest of `taking`'s
  // render node if the longest held it and its budget asked more than any
  // before: the film-interval hint's figures (frame_report.h), whether a
  // block carries it or the frame ends first.
  static void NoteHeld(Taking& taking, const FilmInterval& interval);

  // Every pass of `film`'s product frame is folded, so none can come back:
  // tells every render node that it has none left of it (an empty block),
  // which ends its feed of that product alone, and serves the requests
  // that waited. A render node that has not committed the frame yet may
  // drop the block, its feeds not begun: Serve tells it again as it asks.
  void End(ProductFilm& film);

  // The film of the product frame `product`; fails when it is not of this
  // frame.
  [[nodiscard]] std::expected<ProductFilm*, Fault> FilmOf(
      remote::ProductFrame product) const;

  // A film of a product frame is due on `member`: lets it go at once when
  // the product's films are free, else once those before it have folded;
  // a film of a product whose films the frame before's write still holds
  // waits for them. Fails when it does not decode or is not of a product
  // of this frame.
  [[nodiscard]] std::expected<void, Fault> Authorize(
      Member& member, std::span<const std::byte> payload);

  // `member`'s film of `product`, whose films are started, is ready: lets
  // it go now, or once those before it have folded.
  void Ready(Member& member, remote::ProductFrame product);

  // Lets `member` send its film of `product`: its cost runs from now.
  void Grant(Member& member, remote::ProductFrame product);

  // Lets the next film of `film`'s product go, if one waits and none is
  // granted.
  void GrantNext(const ProductFilm& film);

  // Begins a partial film of `member`, from its header: it must fit its
  // product, hold no pass folded before, and have been let go; fails
  // otherwise, or when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Begin(
      const Member& member, std::span<const std::byte> payload);

  // Folds the next chunk of a partial film of `member`; once the film is
  // whole, measures the render node's rate from it, and lets the next film
  // of the product go, if one waits. Fails when it does not decode, or does
  // not fold: of no film let go, or beyond its film.
  [[nodiscard]] std::expected<void, Fault> Take(
      Member& member, std::span<const std::byte> payload);

  // A film of `product` from `member`, `into`'s, has folded whole into it,
  // which held `before` passes: its passes are no more `member`'s to hold;
  // measures the render node's rate and the film's cost from it, counts it
  // into the progress and the display, lets the next film of the product
  // go, if one waits, and ends the product frame once every pass of it is
  // folded.
  void Folded(Member& member, ProductFilm& into, remote::ProductFrame product,
              std::uint64_t before);

  // Measures `member`'s rate on `film`'s product from its film of the
  // passes of `film.arriving` that has just folded whole: its passes over
  // the time since its last film, or its first block. A film that took no
  // time measures nothing.
  void Measure(const Member& member, ProductFilm& film);

  // Measures what `member`'s film of `film`'s product, just folded whole,
  // cost the coordinator: the time from its grant until now, of which its
  // folds took `film.folding`. Adds it to the render node's film costs and
  // to the frame's measures of it, and chooses T again.
  void Cost(Member& member, const ProductFilm& film);

  // Chooses T again for each render node in the run whose films have a
  // cost, among the render nodes in the run now
  // (include/umbra/coordinator/film_interval.h): as a film changes a
  // render node's cost, and as one joins or leaves, which changes their
  // number. Each T that changes is logged at debug; its next block carries
  // it. A T the longest held counts into the frame's measures at once, so
  // that the hint fires though no block follows.
  void Retime();

  // Logs at debug that `member`'s T is now `chosen`'s, with the cost and
  // the number of render nodes it was chosen from, and what the budget
  // asked for when the longest held it.
  static void LogInterval(const Member& member, const FilmInterval& chosen);

  // A heartbeat of `member`: counts the passes it says it has finished of
  // each product frame of this frame into their progress; one of another
  // frame counts nothing. Fails when it does not decode.
  [[nodiscard]] std::expected<void, Fault> Hear(
      const Member& member, std::span<const std::byte> payload);

  // Moves the display and the progress lines on to the oldest product frame
  // not yet whole: shows its line and its film, if any is folded yet, after
  // ending those of each product frame before it that is whole.
  void Advance();

  // Shows `film`'s line, and its film on the display, if any, with what is
  // folded of it so far.
  void StartShowing(const ProductFilm& film);

  // A film ready whose product's films the frame before's write still
  // held: whose, and of which product frame.
  struct WaitingFilm {
    std::uint32_t sender = 0;
    remote::ProductFrame product;
  };

  std::uint32_t frame_;
  const remote::FrameAnnouncement* announced_;
  Members* members_;
  std::vector<std::unique_ptr<ProductFilm>>* films_;
  std::vector<FilmFold>* folds_;
  const FilmRelease* previous_;
  Pace* pace_;
  // Whether render nodes may join from a cluster, and, without one,
  // whether the render node the run counts on may still join.
  Cluster cluster_;
  const RenderNodeAwaited* awaited_;
  // What asks the run to stop, and its checkpoints; null for none.
  render::RunControl* UMBRA_NULLABLE control_;
  // What confirms a cancel, over the run's frames.
  CancelConfirmation* confirmation_;
  Checkpoints* UMBRA_NULLABLE checkpoints_;
  FrameBook* book_;
  const Settle* settle_;
  render::Display* UMBRA_NULLABLE display_;
  // Whether the products have their views of the frame, from a render
  // node's commit of it.
  enum class Viewed : std::uint8_t { kNo, kYes };
  Viewed viewed_ = Viewed::kNo;
  // Whether the run is suspending: every render node has been asked to
  // stop, and no block goes out.
  enum class Suspending : std::uint8_t { kNo, kYes };
  Suspending suspending_ = Suspending::kNo;
  // Why the run has no render node left, once it has none without a
  // cluster.
  std::optional<core::Error> abandoned_;
  // What it measures of each render node that takes part in the frame, by
  // its number.
  std::map<std::uint32_t, Taking> taking_;
  // The films ready of products whose films the frame before's write
  // still held, in the order they came.
  std::vector<WaitingFilm> waiting_;
  // The render nodes whose block request waits, by number, in the order
  // they asked.
  std::vector<std::uint32_t> waiting_requests_;
  // The products, by index, whose end a render node, by number, was told
  // of once its feeds of the frame had begun.
  std::set<std::pair<std::uint32_t, std::uint32_t>> told_ended_;
  // The index of the product frame shown: its line, and its film on the
  // display, if any.
  std::size_t shown_ = 0;
  // Whether that product frame's line and film are shown yet.
  enum class Turn : std::uint8_t { kWaiting, kShowing };
  Turn turn_ = Turn::kWaiting;
  // Its film on the display, while it shows; none without a display.
  std::optional<FilmDisplay> shown_film_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_FRAME_RUN_H_
