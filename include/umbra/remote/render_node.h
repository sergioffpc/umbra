// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node's service: what a render node does for the coordinator
// that welcomed it, over its one connection, as
// include/umbra/remote/protocol.h lays the messages out.
//
// A render node renders on its own machine's devices from a stage it opens
// itself: no scene crosses the network. Given the run (kRun), it opens the
// scene's file by the path the coordinator gives, from the same file
// system, and joins (kJoin) with its host, its devices, the identity of the
// stage it opened and how long the load took; one that cannot open the
// stage, or digest its layers, leaves (kLeave) instead, saying why. The
// coordinator accepts it (kAccepted) only when the identity is its own, and
// refuses it (kRefused) otherwise, saying what differs, which the render
// node warns of. A render node may join at any time: the run tells it the
// frame in progress, which it is announced next, and it syncs that frame
// straight from the load. Once accepted, it renders each frame the coordinator
// announces (kFrame): it commits the frame, synced already, on every device,
// each device that ran out of memory at this commit or an earlier one
// sitting it out (kCommitted), then asks for blocks of passes (kBlockRequest)
// and feeds them to its devices through one feed per product frame
// (include/umbra/remote/blocks.h). Its devices take batches from the feeds as
// from a local counter, product after product, and it sends back partial films
// of each product frame, each the merge of what its devices rendered since the
// last: it says one is due (kFilmReady) and sends it once the coordinator lets
// it (kFilmSend), header then chunks (kFilmHeader, kFilmChunk), its block
// requests going out between two chunks; the coordinator folds it into its
// own (include/umbra/coordinator/film_fold.h). A device decides whether to
// ask for passes or a film between two of its batches, on its own thread,
// under the render node's lock over its feeds, but never sends: what it asks
// for is queued, and a thread of the render node's sends it, so that a
// stalled connection never stalls a device.
//
// Frames one after another, one synced ahead. The coordinator announces
// frame N+1 once every pass of N is folded, so no device ever holds two
// frames, and a render node never goes back to one. Its host syncs N+1
// through Hydra while its devices render N, so that the sync, which reads
// the stage, dices and builds the change set, costs no render time; the
// devices commit it only on N+1's announcement, from their own memory
// (docs/adr/0036-frames-render-one-after-another.md):
//
//   host      sync N+1 ──┐              sync N+2 ──┐
//   devices   render N ──────┤ commit N+1, render N+1 ──┤ commit N+2 …
//                            kFrame N+1                 kFrame N+2
//
// A render node that joined at the end of a frame may be on it still,
// asking for passes it has none left of, when the next is announced: the
// announcement ends the frame's feeds, and its devices leave it, as the
// coordinator has.
//
// The products the coordinator announces must be those the render node's
// own sync evaluated, path by path, in order: otherwise the two read
// different settings, and the render node leaves (kLeave), naming both
// lists.
//
// The render node asks for passes while the passes it holds, received and
// not yet taken by a device, are fewer than its devices that fit the
// frame, one request at a time, so that no device waits for a round trip
// while the frame has passes. Blocks come oldest product with passes to
// hand out first, so a block of a later product comes while the films of
// an earlier one are on their way: a device whose feed holds nothing
// leaves it for a feed that holds passes, and goes back to it if a block
// of it comes later (include/umbra/remote/blocks.h). An empty block tells
// the render node that the product has no pass left at all, every pass of
// it folded, and it finishes the product.
//
// A partial film of a product frame holds the passes its devices rendered
// since the last one, whole passes only, made by swap and zero
// (include/umbra/device/host_film.h). It is due once T, the film interval
// the last block received gave (kBlock; kFirstFilmInterval before the
// first), which the coordinator chooses
// (include/umbra/coordinator/film_interval.h), has passed since the last
// one, or since the product
// frame started, and a pass has finished since: the first device to
// finish a batch after T asks every device to hand its film over after
// the batch it renders, and once it has, the film is said due. When the
// coordinator lets it go, what the devices handed over by then goes, while
// they render on, and T runs again from then, while it goes; a film due
// meanwhile is said due once it is out. So a render node whose
// batches take longer than T sends one film per batch, a slow link
// stretches the interval by itself, and the coordinator measures from the
// films how fast the render node renders. Once every device has left a
// product frame, what they handed over since goes at once, as its last
// film, so that the coordinator can close it.
//
// Leaving. A render node leaves the run cleanly when the coordinator asks
// it to (kStop), when it is itself asked to stop, or when a device fails
// with an error other than "the frame does not fit", which halts its
// render: its feeds hand out no more passes, its devices finish the batch
// each holds, the film of every product frame in progress goes, as at the
// product frame's end, and only then does it leave (kLeave), saying why,
// and, for a failure, the error. So no pass it rendered is lost; the
// coordinator hands out again the passes it held and sent in no film, and
// the run goes on without it. A render node whose coordinator is gone, its
// connection closed, or silent for kSilence of the clock, its heartbeats
// included (include/umbra/remote/liveness.h), closes the connection and
// ends the run (kCoordinatorLost): its caller destroys its devices with
// the stage, and searches again.
//
// A device that waits for passes, while a block it asked for is on its
// way, or until the coordinator ends the product frame, first hands its
// film over, and the product frame's film is then due at once, whatever T
// says (device::FeedIdle): the coordinator ends a product frame only once
// every pass of it is folded (include/umbra/coordinator/coordinator.h), so
// passes held back for T would hold every render node up.
//
// Every second, a heartbeat tells the coordinator that the render node is
// there, and how many passes of each product frame of the current frame
// its devices have finished, sent in a film or not, so that the
// coordinator's progress moves between two films
// (include/umbra/coordinator/product_progress.h).
//
// Figures. Once a frame is over, as the next is announced or the run ends
// (kEnd), the render node sends what it measured of it (kFigures,
// include/umbra/remote/render_node_figures.h): the stage's sync, commit
// and render of it, each device's time waiting for work, the time its
// devices waited while a film went out, its peak RSS and its machine's
// state over the frame; the load with the first frame it renders. One
// that leaves cleanly sends them with its leave. The coordinator alone
// sums them up, reports them and reads its hints from them.
//
// What renders the frames, the stage and its sync, is the render
// delegate's, behind NodeStage, so that this module holds no Hydra; the
// caller opens it, through OpenSession with the feeds this service gives.

#ifndef UMBRA_REMOTE_RENDER_NODE_H_
#define UMBRA_REMOTE_RENDER_NODE_H_

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// The stage a render node opened, which renders the run's frames on its
// devices, one at a time, each product's passes from the feeds the service
// gave it when it was opened. A frame is synced on the host first, while
// the frame before renders, then committed on the devices, then finished;
// the next frame is synced only once the frame before it is committed.
class NodeStage {
 public:
  NodeStage() = default;
  NodeStage(const NodeStage&) = delete;
  NodeStage& operator=(const NodeStage&) = delete;
  NodeStage(NodeStage&&) = delete;
  NodeStage& operator=(NodeStage&&) = delete;
  virtual ~NodeStage() = default;

  // The identity of the stage it opened: a digest of each layer it used,
  // and of the color configuration (include/umbra/render/stage_identity.h),
  // which the coordinator compares with its own. Fails when a layer cannot
  // be read.
  [[nodiscard]] virtual std::expected<render::StageIdentity, core::Error>
  Identity() const = 0;

  // Syncs the stage at `time_code`, none for the default time, on the host
  // alone: the devices, which may render the frame before, are not
  // touched. Its products take their feeds from the service's
  // ProductPasses as it syncs. Gives the prim paths of its products, in the
  // RenderSettings' order: the settings' own path for their implicit one.
  [[nodiscard]] virtual std::expected<std::vector<std::string>, core::Error>
  SyncFrame(std::optional<double> time_code) = 0;

  // How each product's camera sees the frame synced last, in the
  // RenderSettings' order, which the render node gives the coordinator with
  // its commit of the frame (kCommitted), for the products' files. A stage
  // that evaluates no camera gives none, as this does.
  [[nodiscard]] virtual std::vector<ProductView> Views() const { return {}; }

  // Commits the frame synced last on every device, once the frame before
  // is finished, and returns once each has committed it or sat it out, with
  // each device's commit, in their order.
  [[nodiscard]] virtual std::expected<std::vector<DeviceCommit>, core::Error>
  CommitFrame() = 0;

  // Returns once every product of the frame committed has rendered, each
  // product's partial films taken through the feeds' ProductPasses as its
  // devices render it and as they leave it.
  [[nodiscard]] virtual std::expected<void, core::Error> FinishFrame() = 0;

  // The figures of the frame FinishFrame finished last, as the stage
  // measured them (include/umbra/render/frame_statistics.h): its sync, its
  // commit, each device's with its fit, and each product's render, each
  // device's passes, time and waits. A stage that measures nothing gives
  // them empty, as this does.
  [[nodiscard]] virtual render::FrameStatistics FrameFigures() const {
    return {};
  }

  // The figures of opening the stage; empty, as here, for a stage that
  // measures nothing.
  [[nodiscard]] virtual render::LoadStatistics LoadFigures() const {
    return {};
  }
};

// Opens the stage of `scene`, a file, with the RenderSettings prim at
// `settings`, its products' passes taken from `passes`, which outlives it.
using StageOpener =
    std::function<std::expected<std::unique_ptr<NodeStage>, core::Error>(
        std::string_view scene, std::string_view settings,
        device::ProductPasses& passes)>;

// The render node, as it introduces itself.
struct RenderNode {
  // Its machine's host name.
  std::string host;
  // The devices its stage renders on, in their order: at least one.
  std::vector<NodeDevice> devices;
};

// How a render node's run ended.
enum class RunEnd : std::uint8_t {
  // The coordinator ended it (kEnd) after its last frame.
  kRunEnded,
  // The coordinator refused the render node.
  kRefused,
  // The connection closed or failed before the run ended.
  kCoordinatorLost,
  // The render node could not open the stage, or sync or render a frame:
  // it left the run, saying why, and closed the connection.
  kFailed,
  // The render node left the run cleanly, as it was asked to (kStop, or
  // `leave`), its films sent, and closed the connection.
  kLeft,
};

// Serves the coordinator of `link`, whose greetings are done, until its
// run ends: opens the stage with `open`, renders every frame it is given
// on `node`'s devices, and sends back the films. `clock` times the load,
// the partial films' interval and the heartbeats; `silence` the
// coordinator's silence, a clock of its own, since a test steps the first
// past T at will. Leaves the run cleanly,
// as kStop does, once `leave` is requested, as SIGINT or SIGTERM on
// `umbra join` request it.
// Logs at info as it joins and leaves, and at warning why it ends early.
// Called on the thread that receives; it renders on threads of its own,
// joined before it returns.
// NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
[[nodiscard]] RunEnd ServeRun(cluster::Link& link, const RenderNode& node,
                              const StageOpener& open,
                              const Clock& clock = SteadyClock(),
                              std::stop_token leave = {},
                              const Clock& silence = SteadyClock());

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_RENDER_NODE_H_
