// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One frame of a run as its rounds go: each acts on one event among the
// render nodes, until the frame ends. It is steps 4 to 4c of run.cc. What a
// pass, a block, a partial film and T are, and why the fold of the partial
// films is the image of every pass rendered, is in
// include/umbra/coordinator/coordinator.h.
//
// The frame runs in rounds on the coordinator's thread, each acting on at
// most one event among the render nodes (members.h): a render node that
// joins, one lost, or a message of one in the run. Its passes, handed out
// in blocks and folded from partial films, are FramePasses'
// (frame_passes.h), and what it measures of each render node
// FrameMeasures' (frame_measures.h). How the frame ends is FrameEnd's.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "checkpoints.h"
#include "frame_measures.h"
#include "frame_passes.h"
#include "frame_write.h"
#include "members.h"
#include "product_frame_state.h"
#include "umbra/cluster/connection.h"
#include "umbra/coordinator/cancel_confirmation.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/coordinator/product_film.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/display.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// The figures the render nodes sent, by frame and render node, until the
// frame's report takes them.
class FrameBook {
 public:
  // Keeps `figures`, of the frame they name, of render node `render_node`.
  void Keep(remote::RenderNodeFigures figures, std::uint32_t render_node) {
    const std::uint32_t frame = figures.frame;
    figures_.insert_or_assign({frame, render_node}, std::move(figures));
  }

  // Whether the figures of frame `frame` of render node `render_node` are in.
  [[nodiscard]] bool Has(std::uint32_t frame, std::uint32_t render_node) const {
    return figures_.contains({frame, render_node});
  }

  // The figures of frame `frame` of render node `render_node`, which it
  // keeps no more; none when it sent none.
  [[nodiscard]] std::optional<remote::RenderNodeFigures> Take(
      std::uint32_t frame, std::uint32_t render_node) {
    const auto found = figures_.find({frame, render_node});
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

// What a frame shares with its run: the product film of each product, by index,
// reserved for the run, which of them the frame before's write still holds,
// what sizes the blocks from frame to frame, whether render nodes may join from
// a cluster, which the run then waits for once it has none, and whether the one
// it counts on without a cluster may still join, what asks the run to stop, if
// anything, and what confirms its cancel, its checkpoints, if any, where the
// render nodes' figures go, and what the run does between two rounds.
struct FrameShares {
  std::vector<ProductFilm>* folds;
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

// One frame of the run, as the coordinator hands it out and folds it.
class FrameRun {
 public:
  // Frame `frame` of `films`, announced as `announced`, rendered by the
  // render nodes of `members`, its product films given from `shares`'
  // folds as each is freed, its blocks sized by, and its rates measured
  // into, `shares`' pace, shown on `display`, if any; all outlive it.
  // NOLINTNEXTLINE(readability-function-size): the frame's inputs, each its
  // own.
  FrameRun(
      const remote::FrameAnnouncement& announced UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
      std::vector<std::unique_ptr<ProductFrameState>>& films
          UMBRA_LIFETIME_CAPTURE_BY_THIS,
      const FrameShares& shares,
      render::Display* UMBRA_NULLABLE display UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(announced.frame),
        announced_(&announced),
        members_(&members),
        films_(&films),
        previous_(shares.previous),
        pace_(shares.pace),
        cluster_(shares.cluster),
        awaited_(shares.awaited),
        control_(shares.control),
        confirmation_(shares.confirmation),
        checkpoints_(shares.checkpoints),
        book_(shares.book),
        settle_(shares.settle),
        measures_(announced.frame, members, *shares.pace),
        passes_(announced.frame, members, films, *shares.folds,
                *shares.previous, *shares.pace, shares.control, display,
                measures_) {}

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

  // The render nodes that took part in the frame, as FrameMeasures::Result
  // gives them.
  [[nodiscard]] std::vector<RenderNodeFrame> Result();

 private:
  // One round of Run: does what the run does between two rounds, starts what it
  // can, ends the frame when it is done or stops, and acts on the next event
  // among the render nodes. Gives how the frame ended, when it did; none while
  // it goes on.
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

  // Writes the periodic checkpoint, when it is due, from the frame's
  // films, read between two folds: only once the frame before is written
  // whole, so that the checkpoint holds every frame not in its files.
  void CheckpointIfDue();

  // Acts on `event`: announces the frame to a render node that joined, acts
  // on an accepted one's message, and returns the passes of one lost, or
  // of one whose message is at fault, warning of it.
  void Handle(const MemberEvent& event);

  // `member` is lost, as `why` says: warns of it, and has it gone.
  void Lose(Member& member, std::string_view why);

  // Announces the frame to `member`, which has just joined: it syncs it
  // straight from its load.
  void Announce(Member& member) const;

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
  // for its product film is let go, and its unsent passes count no more
  // in the progress. Without a render node left, the run waits for one
  // with a cluster, and the frame is abandoned without; a run suspending
  // waits for none.
  void Gone(Member& member, std::string_view why, Loss loss);

  std::uint32_t frame_;
  const remote::FrameAnnouncement* announced_;
  Members* members_;
  std::vector<std::unique_ptr<ProductFrameState>>* films_;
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
  // What it measures of each render node, and its passes, which measure
  // into it.
  FrameMeasures measures_;
  FramePasses passes_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
