// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One frame of a run, round by round, until the frame ends. This file
// covers steps 4 to 4c of run.cc. What a pass, a block, a partial film and
// T are is in include/umbra/coordinator/run/coordinator_node.h. That file also
// says why the fold of the partial films is the image of every pass rendered.
//
// The frame runs in rounds on the coordinator node's thread. Each round acts on
// at most one event among the render nodes (members.h):
// - a render node joins;
// - a render node is lost;
// - a render node in the run sends a message.
// FramePasses (frame_passes.h) hands out the passes in blocks, and folds
// them from partial films. FrameMeasures (frame_measures.h) measures each
// render node. FrameEnd says how the frame ends.

#pragma once

#include <chrono>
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
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/coordinator/run/cancel_confirmation.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The figures that the render nodes sent, by frame and render node. The
// book keeps them until the frame's report takes them.
class FrameBook {
 public:
  // Keeps `figures` of render node `render_node`, under the frame they name.
  void Keep(network::protocol::RenderNodeFigures figures,
            base::identity::RenderNodeId render_node) {
    const base::quantity::FrameIndex frame = figures.frame;
    figures_.insert_or_assign({frame, render_node}, std::move(figures));
  }

  // Whether the book holds the figures of frame `frame` of render node
  // `render_node`.
  [[nodiscard]] bool Has(base::quantity::FrameIndex frame,
                         base::identity::RenderNodeId render_node) const {
    return figures_.contains({frame, render_node});
  }

  // Takes the figures of frame `frame` of render node `render_node` out of
  // the book. None when the render node sent none.
  [[nodiscard]] std::optional<network::protocol::RenderNodeFigures> Take(
      base::quantity::FrameIndex frame,
      base::identity::RenderNodeId render_node) {
    const auto found = figures_.find({frame, render_node});
    if (found == figures_.end()) {
      return std::nullopt;
    }
    network::protocol::RenderNodeFigures figures = std::move(found->second);
    figures_.erase(found);
    return figures;
  }

 private:
  std::map<std::pair<base::quantity::FrameIndex, base::identity::RenderNodeId>,
           network::protocol::RenderNodeFigures>
      figures_;
};

// What the run does between two rounds of a frame's loop: it reports the
// frame before, once that frame is over. Fails with the write's error when
// that frame could not be written.
using Settle = std::function<std::expected<void, base::core::Error>()>;

// What a frame shares with its run:
// - `product_films`: the product film of each product, by index, reserved for
//   the run;
// - `previous`: which of them the write of the frame before still holds;
// - `pace`: what sizes the blocks, from frame to frame;
// - `cluster`: whether render nodes may join from a cluster. With one, the
//   run waits for a render node once it has none;
// - `awaited`: without a cluster, whether the render node the run counts
//   on may still join;
// - `control`: what asks the run to stop, if anything;
// - `confirmation`: what confirms a cancel;
// - `checkpoints`: the run's checkpoints, if any;
// - `book`: where the render nodes' figures go;
// - `settle`: what the run does between two rounds.
struct FrameShares {
  std::vector<contract::film::ProductFilm>* product_films;
  const FilmRelease* previous;
  Pace* pace;
  Cluster cluster;
  const RenderNodeAwaited* awaited;
  checkpoint::RunControl* UMBRA_NULLABLE control;
  CancelConfirmation* confirmation;
  Checkpoints* UMBRA_NULLABLE checkpoints;
  FrameBook* book;
  const Settle* settle;
};

// How a frame's hand-out ended, when it did not fail.
enum class FrameEnd : std::uint8_t {
  // Every product holds every pass, so the frame can be written.
  kRendered,
  // The run was asked to suspend. Every render node has left or is lost,
  // and the films they sent are folded.
  kSuspended,
  // The run was asked to cancel.
  kCancelled,
  // The last render node was lost, or left, and there is no cluster to wait
  // on. The run fails, as FrameRun::abandoned() says.
  kAbandoned,
};

// One frame of the run, as the coordinator node hands out and folds its passes.
class FrameRun {
 public:
  // The frame that `announced` announces, whose product frames are
  // `product_frames`:
  // - the render nodes of `members` render it;
  // - each product film comes from `shares.folds` as the write of the frame
  //   before frees it;
  // - `shares.pace` sizes the blocks and keeps the rates;
  // - `display`, if any, shows the films.
  // Every argument outlives the object.
  // NOLINTNEXTLINE(readability-function-size): the frame's inputs, each its
  // own.
  FrameRun(const network::protocol::FrameAnnouncement& announced
               UMBRA_LIFETIME_CAPTURE_BY_THIS,
           Members& members UMBRA_LIFETIME_CAPTURE_BY_THIS,
           std::vector<std::unique_ptr<ProductFrameState>>& product_frames
               UMBRA_LIFETIME_CAPTURE_BY_THIS,
           const FrameShares& shares,
           image::Display* UMBRA_NULLABLE display
               UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : frame_(announced.frame),
        announced_(&announced),
        members_(&members),
        product_frames_(&product_frames),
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
        passes_(announced.frame, members, product_frames, *shares.product_films,
                *shares.previous, *shares.pace, shares.control, display,
                measures_) {}

  // Hands out and folds the frame's passes until every product holds every
  // pass. Meanwhile it shows the passes, and announces the frame to each
  // render node that joins. It also writes the periodic checkpoint when it
  // is due. The loop ends early when the run is asked to stop. It ends too
  // when no render node is left and there is no cluster.
  [[nodiscard]] std::expected<FrameEnd, base::core::Error> Run();

  // Why the run has no render node left, once the frame is abandoned
  // (FrameEnd::kAbandoned). The code is kUnavailable, and the message names
  // the last render node.
  [[nodiscard]] const std::optional<base::core::Error>& abandoned() const
      UMBRA_LIFETIMEBOUND {
    return abandoned_;
  }

  // When the coordinator node received the frame's first kCommitted, from
  // any render node. The frame's render phase starts there. None while no
  // render node has committed the frame.
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>
  first_committed() const {
    return first_committed_;
  }

  // The render nodes that took part in the frame, as FrameMeasures::Result
  // gives them.
  [[nodiscard]] std::vector<RenderNodeFrame> Result();

 private:
  // One round of Run:
  // 1. does what the run does between two rounds, and starts what it can;
  // 2. ends the frame when it is done, or when the run stops;
  // 3. acts on the next event among the render nodes.
  // Gives how the frame ended, or none while the frame goes on.
  [[nodiscard]] std::expected<std::optional<FrameEnd>, base::core::Error>
  Round();

  // Fails with kResourceExhausted, naming the frame, once no device fits
  // it. That is when every live render node has committed the frame with a
  // fit of 0 devices. A render node whose fit is not known yet does not
  // count as unfit. The check passes while a render node joins, since it
  // may fit the frame. It passes too while the run stops and its render
  // nodes leave.
  [[nodiscard]] std::expected<void, base::core::Error> CheckSomeDeviceFits()
      const;

  // Begins a round. Does what the run does between two rounds, and moves
  // the display and the progress lines on. Then starts the product films
  // that the write of the frame before freed. Fails as those steps do.
  [[nodiscard]] std::expected<void, base::core::Error> BeginRound();

  // Waits a moment for the next event among the render nodes, and acts on
  // it. Fails as Members::Next does.
  [[nodiscard]] std::expected<void, base::core::Error> Listen();

  // Acts on what the run was asked:
  // - It takes the interrupts counted since the last round. They may
  //   confirm a cancel (include/umbra/coordinator/run/cancel_confirmation.h).
  // - A cancel ends the frame at once.
  // - A suspend asks every render node to stop (kStop), the first time
  //   only. The frame ends once no render node is left, and every film they
  //   sent is folded.
  // Gives none while the frame goes on.
  [[nodiscard]] std::optional<FrameEnd> Stop();

  // Starts suspending the run. The coordinator node sends no block from now on,
  // and drops the block requests that waited. It asks every render node to
  // stop (kStop).
  void StartSuspending();

  // Abandons the run when it waits for a render node that will never come.
  // That render node is the one the run counts on (RunRequest::awaited). It
  // is gone, or it was lost before it joined. This applies only without a
  // cluster, and with no render node in the run or joining it. A render node
  // that ends before it joins closes no connection the coordinator node
  // holds. So nothing else tells the coordinator node. A render node lost
  // before it joined, as one that hangs, may still run. But its connection
  // is closed, so it joins no more.
  void AbandonIfTheAwaitedIsGone();

  // Writes the periodic checkpoint when it is due, from the frame's films,
  // read between two folds. It writes only once the frame before is written
  // whole. So the checkpoint holds every frame that is not in its files.
  void CheckpointIfDue();

  // Acts on `event`. Announces the frame to a render node that joined, and
  // acts on a message of an accepted render node. Returns the passes of a
  // render node that is lost, or whose message is at fault, and warns of
  // it.
  void Handle(const MemberEvent& event);

  // Handles `member`, lost as `why` says. Warns of the loss, and has the
  // render node gone.
  void Lose(Member& member, std::string_view why);

  // Announces the frame to `member`, which has just joined. The render node
  // syncs the frame right after it loads the stage.
  void Announce(Member& member) const;

  // Acts on one message of `member`. Fails with what was wrong with the
  // message.
  [[nodiscard]] std::expected<void, Fault> Act(
      Member& member, const network::transport::Received& received);

  // Keeps `member`'s commit of the frame, with each device's fit, and logs
  // it. The first commit of the frame that carries the products' views
  // gives those views to the products, for their files. Fails when the
  // commit does not decode.
  [[nodiscard]] std::expected<void, Fault> Committed(
      Member& member, std::span<const std::byte> payload);

  // Gives each product of the frame its view from `views`, a render node's
  // views of the frame. It does so once, since every render node's sync
  // evaluates the same cameras of the same stage. Views for another number
  // of products are not the frame's, and it ignores them.
  void View(const std::vector<network::protocol::ProductView>& views);

  // Keeps `member`'s figures of a frame for the frame's report. Fails when
  // the figures do not decode.
  [[nodiscard]] std::expected<void, Fault> Figures(
      const Member& member, std::span<const std::byte> payload);

  // Handles `member` leaving the run after it sent its films. A leave caused
  // by a failure logs a warning. A clean leave logs a line at info. The
  // passes the render node held return. The book keeps the figures that the
  // leave carries, for the frame's report. Fails when the leave does not
  // decode.
  [[nodiscard]] std::expected<void, Fault> Left(
      Member& member, std::span<const std::byte> payload);

  // Handles `member`, gone as `why` says: lost, or left.
  // 1. The coordinator node removes the render node from the run.
  // 2. Every pass it held of the frame returns, to be handed out again
  //    first.
  // 3. The coordinator node drops the film the render node was sending, if any.
  //    It grants the next film that waits for that product film.
  // 4. The passes the render node had not sent leave the progress.
  // With no render node left, a run with a cluster waits for one. Without a
  // cluster, the frame is abandoned. A run that is suspending waits for
  // none.
  void Gone(Member& member, std::string_view why, Loss loss);

  base::quantity::FrameIndex frame_;
  const network::protocol::FrameAnnouncement* announced_;
  Members* members_;
  std::vector<std::unique_ptr<ProductFrameState>>* product_frames_;
  const FilmRelease* previous_;
  Pace* pace_;
  // Whether render nodes may join from a cluster. Without one, `awaited_`
  // says whether the render node the run counts on may still join.
  Cluster cluster_;
  const RenderNodeAwaited* awaited_;
  // What asks the run to stop. Null when nothing does.
  checkpoint::RunControl* UMBRA_NULLABLE control_;
  // What confirms a cancel, across the run's frames.
  CancelConfirmation* confirmation_;
  // The run's checkpoints. Null when the run writes none.
  Checkpoints* UMBRA_NULLABLE checkpoints_;
  FrameBook* book_;
  const Settle* settle_;
  // Whether the products have their views of the frame, from a render
  // node's commit of it.
  enum class Viewed : std::uint8_t { kNo, kYes };
  Viewed viewed_ = Viewed::kNo;
  // Whether the run is suspending. Every render node has then been asked
  // to stop, and no block goes out.
  enum class Suspending : std::uint8_t { kNo, kYes };
  Suspending suspending_ = Suspending::kNo;
  // Why the run has no render node left, once it has none and no cluster.
  std::optional<base::core::Error> abandoned_;
  // See first_committed().
  std::optional<std::chrono::steady_clock::time_point> first_committed_;
  // What the coordinator node measures of each render node, and the frame's
  // passes. The passes record their measures into `measures_`.
  FrameMeasures measures_;
  FramePasses passes_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
