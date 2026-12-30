// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One frame of a run, from its announcement until every pass of it is folded,
// or the run stops. include/umbra/coordinator/run/coordinator_node.h says what
// happens in a frame. This file is the loop that makes it happen.
//
// Rounds. The coordinator node's thread runs the frame in rounds. In each
// round, it takes at most one event from the render nodes: one joins, one is
// lost, or one has sent a message (src/coordinator/run/members.h). Before that,
// it looks at everything else that may be due: the write of the frame before, a
// request to stop, a checkpoint. So one thread does it all, and none of it
// waits long.
//
// Three classes share the work. FrameRun runs the rounds. FramePasses hands out
// the passes and folds the films (frame_passes.h). FrameMeasures measures the
// render nodes (frame_measures.h).
//
// The frame ends in one of four ways (FrameEnd), or with an error.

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
#include "frame_learning.h"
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

// The figures that the render nodes sent, by frame and render node. A render
// node sends those of a frame when the next frame is already in progress. So
// the book keeps them until the report of their frame takes them.
//
// What a render node makes the book keep has a limit. A render node sends the
// figures of a frame once it has rendered it, so after the run has announced
// that frame. The book keeps the figures of the frames that the run has
// announced, and of each of them the last that a render node sent. So, of
// each render node, it holds at most one set of figures for each frame that
// the run has reached, whatever frames the render node's messages name.
class FrameBook {
 public:
  // Says that the run announces frame `frame`. The run announces its frames
  // in order.
  void Announce(base::quantity::FrameIndex frame) { announced_ = frame; }

  // Whether the run has announced frame `frame`: it is the frame announced
  // last, or one before it.
  [[nodiscard]] bool HasAnnounced(base::quantity::FrameIndex frame) const {
    return announced_.has_value() && frame <= *announced_;
  }

  // Keeps `figures` of `member`, under the frame they name. They replace
  // those that the book holds of that frame and render node. Figures of a
  // frame that the run has not announced are logged and dropped.
  void Keep(network::protocol::RenderNodeFigures figures, const Member& member);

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
  // The frame that the run announced last. None before the first.
  std::optional<base::quantity::FrameIndex> announced_;
  // The figures kept, by frame and render node.
  std::map<std::pair<base::quantity::FrameIndex, base::identity::RenderNodeId>,
           network::protocol::RenderNodeFigures>
      figures_;
};

// What the run does between two rounds: it reports the frame before, once that
// is over. Fails with the write's error when the frame before could not be
// written.
using Settle = std::function<std::expected<void, base::core::Error>()>;

// What a frame shares with its run:
// - `product_films`: the product film of each product, by index, reserved for
//   the run;
// - `previous`: which of them the write of the frame before still holds;
// - `pace`: what sizes the zones, kept from frame to frame;
// - `cluster`: whether render nodes may join from a cluster;
// - `awaited`: without a cluster, whether the render node that the run counts
//   on may still join;
// - `control`: what asks the run to stop, if anything;
// - `confirmation`: what confirms a cancel;
// - `checkpoints`: the run's checkpoints, if any;
// - `book`: where the figures of the render nodes go;
// - `settle`: what the run does between two rounds;
// - `learning`: the frame's learning phase (frame_learning.h).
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
  FrameLearning* learning;
};

// How a frame ended, when it did not fail.
enum class FrameEnd : std::uint8_t {
  // Every product holds every pass, so the frame can be written.
  kRendered,
  // The run was asked to suspend. Every render node has left or is lost,
  // and the films they sent are folded.
  kSuspended,
  // The run was asked to cancel.
  kCancelled,
  // No render node is left, and none comes: there is no cluster to wait for
  // another, or the listener has failed. The run fails for the reason that
  // FrameRun::abandoned() gives.
  kAbandoned,
};

// One frame of the run, as the file's description says.
class FrameRun {
 public:
  // The frame that `announced` announces:
  // - `product_frames` holds the state of its products;
  // - the render nodes of `members` render it;
  // - `shares` is what it shares with the run;
  // - `display`, if there is one, shows its films.
  // Every argument but `shares` outlives the object, and so does what `shares`
  // points at.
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
        learning_(shares.learning),
        measures_(announced.frame, members, *shares.pace),
        passes_(announced.frame, members, product_frames, *shares.product_films,
                *shares.previous, *shares.pace, shares.control, display,
                measures_) {
    if (learning_->IsHolding()) {
      passes_.Hold();
    }
  }

  // Runs the frame, round after round, until it ends. A render node that joins
  // meanwhile is told of the frame.
  [[nodiscard]] std::expected<FrameEnd, base::core::Error> Run();

  // Why the run has no render node left, once the frame is abandoned
  // (FrameEnd::kAbandoned). The code is kUnavailable, and the message names
  // the last render node, or says why none comes.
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
  // 1. Does what is due (BeginRound).
  // 2. Ends the frame if every pass is folded, or if the run stops.
  // 3. Writes the periodic checkpoint if it is due.
  // 4. Takes one event from the render nodes, and acts on it.
  // Returns how the frame ended, or none while it goes on.
  [[nodiscard]] std::expected<std::optional<FrameEnd>, base::core::Error>
  Round();

  // Fails with kResourceExhausted, naming the frame, when no device can render
  // it: every render node in the run has committed it, and none has a device
  // with room for it. The error names what filled each device's memory, and
  // the bytes of the frame's changes, each with its largest kinds
  // (contract::metric::HeldText). No render node would then ask for passes. It
  // does not fail while a render node is joining, since that one may have room,
  // nor while the run stops.
  [[nodiscard]] std::expected<void, base::core::Error> CheckSomeDeviceFits()
      const;

  // Does what is due at the start of a round:
  // - what the run does between two rounds (Settle);
  // - moves the learning phase on, and answers the zone requests it held
  //   once the field has gone out. Fails as the learning phase fails;
  // - begins the products' progress once a render node has committed the
  //   frame, or once every product is done, and moves the display and the
  //   progress line on;
  // - starts each product whose product film the write of the frame before has
  //   freed.
  [[nodiscard]] std::expected<void, base::core::Error> BeginRound();

  // Whether every product of the frame holds all its passes.
  [[nodiscard]] bool IsEveryProductDone() const;

  // Acts on what the run was asked:
  // - It looks for new interrupts, which may confirm a cancel
  //   (include/umbra/coordinator/run/cancel_confirmation.h).
  // - A cancel ends the frame at once.
  // - A suspend asks every render node to stop, once. The frame ends when none
  //   is left in the run. Each has then sent its films and left, or is lost.
  // Returns none while the frame goes on.
  [[nodiscard]] std::optional<FrameEnd> Stop();

  // Starts to suspend the run: hands out no more zones, forgets the requests
  // that wait, and asks every render node to stop.
  void StartSuspending();

  // Asks `member` to stop (kStop), and starts the wait for its films
  // (Member::leaving).
  void AskToStop(Member& member) const;

  // Notes that `member`, asked to stop, has sent a message of `kind`. A part
  // of a film starts the wait for its films anew: kFilmReady, kFilmHeader or
  // kFilmChunk. No other message does.
  void NoteLeaving(Member& member, network::transport::MessageKind kind) const;

  // Judges each render node that was asked to stop by the wait for its films
  // (src/coordinator/run/hang_watch.h). Warns of
  // one that is slow, and loses one that hangs. A render node whose film
  // waits for its turn is not at fault, so its wait starts anew
  // (FramePasses::IsWaitingForItsTurn).
  void LoseTheHung();

  // Abandons the run when it waits for a render node that never comes. That can
  // happen in a run without a cluster, which counts on the one render node that
  // it started (RunRequest::awaited). That one may end before it connects, and
  // no connection closes to say so. Or it was lost before this frame, as when
  // its whole process is stopped while it opens its stage. Its process may
  // still be there, but its connection is closed. Nothing happens while a
  // render node is in the run or joining.
  void AbandonIfTheAwaitedIsGone();

  // Abandons the run when no render node is left in it, and none can join,
  // since the listener has failed (Members::ListenerFailure). A run of a
  // cluster would wait forever otherwise. Nothing happens while a render node
  // is in the run or joining.
  void AbandonIfNoneCanJoin();

  // Writes the periodic checkpoint when it is due. It waits until the frame
  // before is written whole. So every frame up to this one is in its files or
  // in the checkpoint.
  void CheckpointIfDue();

  // Acts on `event`: tells a render node that joined of the frame, acts on a
  // message, or takes a lost render node out of the run. A render node whose
  // message is at fault is lost too.
  void Handle(const MemberEvent& event);

  // Warns that `member` is lost, for `why`, and takes it out of the run.
  void Lose(Member& member, std::string_view why);

  // Announces the frame to `member`, which has just joined.
  void Announce(Member& member) const;

  // Acts on one message of `member`. Fails with what was wrong with the
  // message.
  [[nodiscard]] std::expected<void, Fault> Act(
      Member& member, const network::transport::Received& received);

  // Handles kCommitted: `member` has loaded a frame into its devices. Keeps
  // which devices had room for it, and logs it. The first commit of this frame
  // says how the cameras see it (View). Fails when the message does not decode.
  //
  // A render node commits a frame once. So one commit is kept of a render node
  // for each frame: a commit of a frame that it has committed, or of a frame
  // that the run has not announced, is logged with which of the two it is,
  // and dropped. It changes nothing, and the render node stays in the run.
  // What the coordinator node keeps of a render node's commits thus has a
  // limit, the frames that the run has reached.
  [[nodiscard]] std::expected<void, Fault> Committed(
      Member& member, std::span<const std::byte> payload);

  // Gives each product the camera's view of the frame, which its file records.
  // Only the first commit counts, since every render node works out the same
  // views from the same stage. Views for another number of products are
  // ignored.
  void View(const std::vector<network::protocol::ProductView>& views);

  // Handles kSmallImage: a chunk of a camera's small image, from the own
  // render node. Shows the image on the display once it is whole
  // (FramePasses::ShowSmallImage). Fails when the chunk does not decode, or
  // does not fit the image.
  [[nodiscard]] std::expected<void, Fault> ShowSmallImage(
      const Member& member, std::span<const std::byte> payload);

  // Handles kFigures: keeps the figures of `member` for the report of their
  // frame. Fails when they do not decode.
  [[nodiscard]] std::expected<void, Fault> Figures(
      const Member& member, std::span<const std::byte> payload);

  // Handles kBye: `member` leaves, after it has sent its films. Keeps the
  // figures that the message may carry, and takes the render node out of the
  // run. Warns when it leaves for a problem (LogLeave). Fails when the message
  // does not decode.
  [[nodiscard]] std::expected<void, Fault> Left(
      Member& member, std::span<const std::byte> payload);

  // Takes `member` out of the run, since it is lost or has left, for `why`:
  // 1. Ends its measures, and closes its connection.
  // 2. Chooses T again for the others, which are fewer now.
  // 3. Takes back the passes that it held, and answers the requests that wait
  //    for some.
  // When no render node is left, a run without a cluster is abandoned, and one
  // with a cluster waits for another to join, unless none can
  // (AbandonIfNoneCanJoin). A run that is suspending does neither.
  void Gone(Member& member, std::string_view why, Loss loss);

  // Adds `passes`, passes of the image taken back from `member`, to its
  // measures, which round only their sum (WholePassesOf).
  void Returned(const Member& member, double passes);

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
  FrameLearning* learning_;
  // Whether the products have their views of the frame, from a render
  // node's commit of it.
  enum class Viewed : std::uint8_t { kNo, kYes };
  Viewed viewed_ = Viewed::kNo;
  // Whether the run is suspending. Every render node has then been asked
  // to stop, and no zone goes out.
  enum class Suspending : std::uint8_t { kNo, kYes };
  Suspending suspending_ = Suspending::kNo;
  // Why the run has no render node left, once it has none and none comes.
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
