// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node's service of its coordinator node's run. A render node serves
// the coordinator node that welcomed it, over its one connection.
// include/umbra/network/protocol/protocol.h lays out the messages.
//
// Joining. A render node renders on its own machine's devices, from a stage
// it opens itself. No scene crosses the network. The render node's hello has
// named its host (include/umbra/network/transport/transport.h). A render
// node joins a run in four steps:
//
// 1. The coordinator node sends the run (kRun). The run names the scene's file
//    and the frame in progress.
// 2. The render node opens the scene's file by that path, from the same
//    file system. A render node that cannot open the stage, or cannot digest
//    its layers, leaves (kBye) and says why.
// 3. The render node says it is ready (kReady). The message holds its
//    devices, the identity of the stage it opened, and how long the load
//    took.
// 4. The coordinator node accepts the render node (kAccepted) when the stage
//    identity is its own. Otherwise the coordinator node refuses it (kRefused)
//    and says what differs. The render node warns of the refusal.
//
// A render node may join at any time. The coordinator node announces the frame
// in progress to it next. The render node syncs that frame straight from the
// load.
//
// Rendering a frame. Once accepted, the render node renders each frame the
// coordinator node announces (kFrame):
//
// 1. The render node commits the frame, already synced, on every device. A
//    device that ran out of memory at this commit, or at an earlier one,
//    sits the frame out. The render node says the commit is done
//    (kCommitted).
// 2. The render node asks for blocks of passes (kBlockRequest). It feeds
//    them to its devices through one feed per product frame
//    (include/umbra/contract/pass/blocks.h).
// 3. The devices take batches from the feeds as from a local counter,
//    product after product.
// 4. The render node sends back partial films of each product frame. Each
//    partial film merges what the devices rendered since the last one.
//
// A partial film goes out in three steps. The render node says a partial
// film is ready (kFilmReady). The coordinator node grants it (kFilmSend). The
// render node sends a header, then chunks (kFilmHeader, kFilmChunk). Block
// requests go out between two chunks. The coordinator node folds the partial
// film into its product film (include/umbra/contract/film/product_film.h).
//
// A device never sends. Between two of its batches, on its own thread, a
// device decides whether to ask for passes or for a partial film. It decides
// under the render node's lock over its feeds. The render node queues the
// request, and a thread of the render node's sends it. So a stalled
// connection never stalls a device.
//
// Frames one after another, one synced ahead. The coordinator node announces
// frame N+1 once every pass of N is folded. So no device ever holds two
// frames, and a render node never goes back to a frame. The host syncs N+1
// through Hydra while the devices render N. The sync reads the stage, dices
// and builds the change set, so it costs no render time. The devices commit
// N+1, from their own memory, only when N+1 is announced
// (docs/adr/0036-frames-render-one-after-another.md):
//
//   host      sync N+1 ──┐              sync N+2 ──┐
//   devices   render N ──────┤ commit N+1, render N+1 ──┤ commit N+2 …
//                            kFrame N+1                 kFrame N+2
//
// A render node that joined at the end of a frame may still be on it when
// the next frame is announced. It may be asking for passes of which the frame
// has none left. The announcement ends the frame's feeds. The devices leave
// the frame, as the coordinator node has.
//
// Products. The coordinator node announces each frame's products by path. They
// must be the products the render node's own sync evaluated, path by path,
// in order. Otherwise the two ends read different settings. The render node
// then leaves (kBye) and names both lists.
//
// Asking for passes. The passes a render node holds are those it received
// and no device has taken yet. The render node asks for passes while it
// holds fewer passes than it has devices that fit the frame. It sends one
// request at a time. So no device waits for a round trip while the frame has
// passes.
//
// The coordinator node hands out the oldest product with passes first. So a
// block of a later product comes while the partial films of an earlier one are
// on their way. A device whose feed holds nothing leaves it for a feed that
// holds passes. The device goes back to the first feed if a block of it comes
// later (include/umbra/contract/pass/blocks.h). An empty block says that the
// product has no pass left at all: every pass of it is folded. The render node
// then finishes the product.
//
// When a partial film is due. A partial film holds the passes the devices
// rendered since the last one, whole passes only. The devices hand their
// device films over by swap and zero (include/umbra/contract/film/host_film.h).
// T is the film interval, which the coordinator node chooses
// (include/umbra/coordinator/run/film_interval.h). The last block received
// (kBlock) gives T. Before the first block, T is kFirstFilmInterval. A
// partial film is due once both hold:
//
// - T has passed since the last partial film, or since the product frame
//   started;
// - a pass has finished since.
//
// The first device to finish a batch after T asks every device to hand its
// device film over after its current batch. Once a device has, the render
// node says the partial film is due. The coordinator node grants it, and the
// render node sends what the devices handed over by then. The devices render
// on meanwhile. T runs again from the grant, while the partial film goes
// out. A partial film that falls due meanwhile is said due once the first is
// out.
//
// So a render node whose batches take longer than T sends one partial film
// per batch. A slow link stretches the interval by itself. The coordinator node
// measures from the partial films how fast the render node renders.
//
// Once every device has left a product frame, what the devices handed over
// since goes at once. It is the product frame's last partial film, so that
// the coordinator node can close the product frame.
//
// A device that waits for passes first hands its device film over. It waits
// while a block it asked for is on its way, or until the coordinator node ends
// the product frame. The product frame's partial film is then due at once,
// whatever T says (contract::pass::FeedIdle). The coordinator node ends a
// product frame only once every pass of it is folded
// (include/umbra/coordinator/run/coordinator_node.h). So passes held back for T
// would hold every render node up.
//
// Leaving. A render node leaves the run cleanly in three cases:
//
// - the coordinator node asks it to (kStop);
// - the render node itself is asked to stop;
// - a device fails with an error other than "the frame does not fit", which
//   halts the render.
//
// A GPU that fails as it renders halts nothing while another device is left
// (include/umbra/device/pipeline/frame_render.h). It sits out the rest of
// the run. The passes in its device film, and the batch it rendered, are
// lost. The render node sends their ranges (kPassesLost), and the
// coordinator node hands them out again. The render node renders on.
//
// A clean leave takes four steps:
//
// 1. The feeds hand out no more passes.
// 2. The devices finish the batch each holds.
// 3. The partial film of every product frame in progress goes out, as at the
//    product frame's end.
// 4. The render node leaves (kBye). It says why, and gives the error of a
//    failure.
//
// So no pass the render node rendered is lost. The coordinator node hands out
// again the passes the render node held and sent in no partial film. The run
// goes on without the render node.
//
// Losing the coordinator node. The coordinator node is lost when its connection
// closes, or when it is silent for kSilence of the clock
// (include/umbra/network/protocol/liveness.h). A heartbeat breaks the silence
// too. The render node then closes the connection and ends the run
// (kCoordinatorNodeLost). Its caller destroys the stage and the devices, and
// searches for a coordinator node again.
//
// Heartbeats. Every second from the run on (kRun), a heartbeat tells the
// coordinator node that the render node is there. So a render node whose
// stage takes long to open is heard meanwhile. Once the render node is
// ready (kReady), the heartbeat also counts the passes the devices
// have finished, for each product frame of the current frame. It counts them
// whether or not a partial film has carried them. So the coordinator node's
// progress moves between two partial films
// (include/umbra/coordinator/run/product_progress.h).
//
// Figures. Once a frame is over, the render node sends what it measured of
// the frame (kFigures, include/umbra/network/protocol/render_node_figures.h). A
// frame is over when the next is announced or the run ends (kEnd). The figures
// hold:
//
// - the stage's sync, commit and render of the frame;
// - each device's time waiting for work;
// - the time the devices waited while a partial film went out;
// - the render node's peak RSS, and its machine's state over the frame;
// - the load, with the first frame the render node renders.
//
// A render node that leaves cleanly sends its figures with its leave. The
// coordinator node alone sums them up, reports them and reads its hints from
// them.
//
// Hydra. The render delegate holds what renders the frames, the stage and
// its sync, behind NodeStage. So this module holds no Hydra. The caller
// opens the stage through render::frontend::session::OpenSession, with the
// feeds this service gives.

#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// The stage a render node opened. It renders the run's frames on the
// render node's devices, one at a time. Each product takes its passes from
// the feeds the service gave when the stage was opened. A frame goes
// through three steps:
//
// 1. The host syncs the frame, while the frame before renders.
// 2. The devices commit the frame.
// 3. The stage finishes the frame.
//
// The next frame syncs only once the frame before it is committed.
class NodeStage {
 public:
  NodeStage() = default;
  NodeStage(const NodeStage&) = delete;
  NodeStage& operator=(const NodeStage&) = delete;
  NodeStage(NodeStage&&) = delete;
  NodeStage& operator=(NodeStage&&) = delete;
  virtual ~NodeStage() = default;

  // The stage identity: a digest of each layer the stage used, and of the
  // color configuration (include/umbra/contract/provenance/stage_identity.h).
  // The coordinator node compares it with its own. Fails when a layer cannot be
  // read.
  [[nodiscard]] virtual std::expected<contract::provenance::StageIdentity,
                                      base::core::Error>
  Identity() const = 0;

  // Syncs the run's frame `number`, counted from 0 (kFrame), on the host
  // alone. The stage is read at `time_code`, or at the default time when
  // there is none. The sync does not touch the devices, which may be
  // rendering the frame before. The frame's products take their feeds from
  // the service's ProductPasses as the sync runs. Gives the prim paths of
  // the products, in the RenderSettings' order. The implicit product takes
  // the settings' own path.
  [[nodiscard]] virtual std::expected<std::vector<std::string>,
                                      base::core::Error>
  SyncFrame(base::quantity::FrameIndex number,
            std::optional<base::quantity::TimeCode> time_code) = 0;

  // How each product's camera sees the frame synced last, in the
  // RenderSettings' order. The render node gives the views to the
  // coordinator node with its commit of the frame (kCommitted). The coordinator
  // node records them in the products' files. A stage that evaluates no camera
  // gives none, as this default does.
  [[nodiscard]] virtual std::vector<protocol::ProductView> Views() const {
    return {};
  }

  // Commits the frame synced last on every device, once the frame before
  // is finished. Returns once each device has committed the frame or sat it
  // out. Gives each device's commit, in the devices' order.
  [[nodiscard]] virtual std::expected<std::vector<protocol::DeviceCommit>,
                                      base::core::Error>
  CommitFrame() = 0;

  // Returns once every product of the frame committed has rendered. The
  // feeds' ProductPasses take each product's partial films as the devices
  // render the product, and as they leave it.
  [[nodiscard]] virtual std::expected<void, base::core::Error>
  FinishFrame() = 0;

  // The figures of the frame FinishFrame finished last, as the stage
  // measured them (include/umbra/contract/metric/frame_statistics.h):
  //
  // - the frame's sync;
  // - its commit, and each device's commit with its fit;
  // - each product's render, with each device's passes, time and waits.
  //
  // A stage that measures nothing gives them empty, as this default does.
  [[nodiscard]] virtual contract::metric::FrameStatistics FrameFigures() const {
    return {};
  }

  // The figures of opening the stage. A stage that measures nothing gives
  // them empty, as this default does.
  [[nodiscard]] virtual contract::metric::LoadStatistics LoadFigures() const {
    return {};
  }

  // What each device says of itself now, in the devices' order
  // (include/umbra/base/machine/live_devices.h). The heartbeat thread calls it,
  // while the devices render. A stage that measures nothing gives none, as
  // this default does.
  [[nodiscard]] virtual std::vector<base::machine::LiveFigures> LiveFigures()
      const {
    return {};
  }
};

// Opens the stage of `scene`, a file, with the RenderSettings prim at
// `settings`. The stage's products take their passes from `passes`, which
// outlives the stage.
using StageOpener =
    std::function<std::expected<std::unique_ptr<NodeStage>, base::core::Error>(
        std::string_view scene, std::string_view settings,
        contract::pass::ProductPasses& passes)>;

// The render node, as it introduces itself once its stage is open. Its
// Link holds its machine's host name, which its hello gave.
struct RenderNode {
  // The devices its stage renders on, in their order. There is at least
  // one.
  std::vector<protocol::NodeDevice> devices;
};

// How a render node's run ended.
enum class RunEnd : std::uint8_t {
  // The coordinator node ended it (kEnd) after its last frame.
  kRunEnded,
  // The coordinator node refused the render node.
  kRefused,
  // The connection closed or failed before the run ended.
  kCoordinatorNodeLost,
  // The render node could not open the stage, or sync or render a frame.
  // It left the run, said why, and closed the connection.
  kFailed,
  // The render node left the run cleanly, as it was asked to (kStop, or
  // `leave`). It sent its partial films, and closed the connection.
  kLeft,
};

// Serves the coordinator node of `link`, whose greetings are done, until its
// run ends. Opens the stage with `open`, renders every frame announced on
// `node`'s devices, and sends back the partial films. The render node's
// lines name it by the link's host. The parameters:
//
// - `clock` times the load, the film interval and the heartbeats;
// - `silence` times the coordinator node's silence. It is a clock of its own,
//   since a test steps `clock` past T at will;
// - `leave`, once requested, makes the render node leave the run cleanly,
//   as kStop does. SIGINT and SIGTERM on `umbra join` request it.
//
// Logs at info as the render node joins and leaves. Logs at warning why the
// run ends early. Runs on the thread that receives. The render runs on
// threads of its own, joined before ServeRun returns.
// NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
[[nodiscard]] RunEnd ServeRun(
    transport::Link& link, const RenderNode& node, const StageOpener& open,
    const protocol::Clock& clock = protocol::SteadyClock(),
    std::stop_token leave = {},
    const protocol::Clock& silence = protocol::SteadyClock());

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
