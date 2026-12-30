// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render node: a process of umbra that renders on the devices of its
// machine, the CPUs and the GPUs, for the coordinator node that directs the
// render. This file owns what a render node is, and what it does in a run.
//
// The problem. An image needs many samples of every pixel, and rendering them
// all may take one machine hours. Several machines can each render some of the
// samples, and the image is the average of them all. But the machines share no
// memory. All that one tells another crosses a network, which is far slower
// than memory. And something has to say who renders what, or two machines would
// render the same samples.
//
// The solution. One process directs, and the others render. The coordinator
// node is `umbra render`. It hands out the work and adds up the results, and
// renders nothing itself (include/umbra/coordinator/run/coordinator_node.h). A
// render node is `umbra join`, on any machine of the cluster, or a process that
// `umbra render` starts beside itself:
//
//   coordinator node                                render node
//
//       ─── the scene's path, the frames ───▶       opens the scene
//       ─── zones ───────────────▶       renders them
//       ◀── partial films ───────────────────       sends the results
//   adds them up, writes the image
//
// Little crosses the network:
//
// - The scene does not cross. The render node gets the path of the scene's
//   file, and opens it itself, from a file system that the machines share.
// - The work crosses as a few numbers. A sample pass is one sample of every
//   pixel (include/umbra/contract/pass/image_tile_counter.h). A zone is a
//   run of image tiles with the passes left of them, such as image tiles 64
//   to 127 through passes 0 to 255 (include/umbra/contract/pass/zone_feed.h).
// - The results cross as partial films. A partial film is what all the devices
//   of the render node have rendered since the last one, merged
//   (include/umbra/contract/pass/product_passes.h).
//
// The two processes talk over one connection, which carries messages in both
// directions (include/umbra/network/transport/connection.h). A name such as
// kRun, below, is a kind of message. include/umbra/network/protocol/protocol.h
// lays each kind out, and draws the whole exchange.
//
// Joining. Both ends have greeted each other
// (include/umbra/network/transport/transport.h). The render node then joins the
// run:
//
// 1. The coordinator node sends the run (kRun): the path of the scene's file,
//    the settings to render it with, the kind of device that the run renders
//    on, the image tile order of every product, and the time code of each
//    frame. The stage gives the image tile order to the devices in the frame
//    parameters.
// 2. The render node compares that kind with its own. A render node has one
//    kind of device, and a run renders on one kind
//    (include/umbra/contract/metric/device_kind.h). If they differ, the render
//    node says so and leaves (kBye). It holds little memory while it waits for
//    the next run, since it opens no scene.
// 3. The render node opens the scene. An open scene is a stage, made of one or
//    more files, its layers (include/umbra/render/frontend/session/session.h).
//    A render node that cannot open the stage, or cannot read one of its layers
//    to identify it, leaves and says why (kBye).
// 4. The render node's devices compile their programs, which only a GPU has.
//    That takes seconds, unless a cache holds them. Meanwhile its heartbeats
//    say how long it has been at it, and the coordinator node shows it.
// 5. The render node says that it is ready (kReady). The message holds its
//    devices, the time the stage took to open, the time its devices took to
//    compile when they compiled, and the stage identity, which tells whether
//    two processes opened the same scene
//    (include/umbra/contract/stage_identity/stage_identity.h).
// 6. The coordinator node compares that identity with its own. It accepts the
//    render node when they are equal (kAccepted). Otherwise it refuses the
//    render node and says what differs (kRefused), and the render node logs a
//    warning.
//
// A render node may join at any time. It starts with the frame in progress.
//
// Rendering a frame. The coordinator node announces each frame (kFrame). The
// render node then takes these steps:
//
// 1. Each device commits the frame: it takes the frame's data into its own
//    memory. A device without enough memory sits out this frame and the rest of
//    the run (include/umbra/device/pipeline/frame_render.h). The render node
//    says which devices fit (kCommitted).
// 2. The render node asks for passes (kZoneRequest), and gets them in zones
//    (kZone). A frame has one or more render products, the image files. The
//    render node keeps one feed of passes per product.
// 3. The devices take their passes from the feeds, a batch at a time, product
//    after product.
// 4. The render node sends partial films of each product.
//
// One frame ahead. Before the devices can commit a frame, the host has to sync
// it: the CPU reads the scene at the frame's time, and converts what changed.
// If the devices waited for that, they would stand still at every frame. So the
// host syncs a frame while the devices render the one before
// (docs/adr/0036-frames-render-one-after-another.md):
//
//   host     │ sync 0 │          │ sync 1 │                 │ sync 2 │
//   devices           │ commit 0 │ render 0      │ commit 1 │ render 1  …
//                                                ▲
//                                                kFrame for frame 1
//
// The devices commit frame 1 only once it is announced. The coordinator node
// announces it once it holds every pass of frame 0. So no device ever holds two
// frames, and no render node goes back to a frame. Each announcement names the
// frame to sync ahead, since a resumed run leaves out the frames that are
// finished already.
//
// A render node may still wait for passes of a frame that has none left when
// the next frame is announced. The announcement ends the feeds of the old
// frame, and its devices leave it.
//
// The same products. The announcement names the frame's products by their
// paths. The render node's own sync has found the products too. The two lists
// must be the same, in the same order. Otherwise the two ends read different
// settings, and the passes of one image would go into another. The render node
// then leaves, and names both lists (kBye).
//
// Asking for passes. A request takes a round trip: the time for the question to
// go and the answer to come back. So the render node asks before its devices
// run out. It asks when the passes that no device has taken yet are fewer than
// the devices that fit the frame. With 2 such devices, it asks once 1 pass or
// none is left. It has one request on its way at a time. So its devices rarely
// wait for passes while the frame still has some.
//
// The coordinator node hands out the passes of the first product that has some
// left. When a device's feed is empty and another feed holds passes, the device
// goes on to that one, and may come back. An empty zone says that a product
// has no pass left for good (include/umbra/contract/pass/zone_feed.h).
//
// When a partial film is due. Each partial film costs time to send and to add
// up. So the render node sends one only every T, the film interval. The
// coordinator node chooses T, and each zone brings it
// (include/umbra/coordinator/run/film_interval.h). Before the first zone, T is
// kFirstFilmInterval. Here one device renders passes 0 to 9 of a product, at
// 0.4 s per pass, with T = 1 s. The coordinator node grants each film at once:
//
//   time, s   0              1.2            2.4            3.6  4.0
//   device    │ 0  │ 1  │ 2  │ 3  │ 4  │ 5  │ 6  │ 7  │ 8  │ 9  │
//   films                    0–2            3–5            6–8  9
//
// A film holds whole passes only. So the first goes at 1.2 s, when the pass
// that was under way at 1 s ends. If a batch takes longer than T, each batch
// goes in a film of its own. The steps of one film:
//
// 1. A device ends a batch and finds that T has passed. It asks every device to
//    hand its film over: each gives what it has rendered, and starts again from
//    zero (include/umbra/contract/film/host_film.h).
// 2. Once the first device has done so, the render node says that a partial
//    film is ready (kFilmReady).
// 3. The coordinator node grants it (kFilmSend). It takes one film per product
//    at a time, so that no whole film waits in memory at either end.
// 4. The render node merges what the devices have handed over by then, and
//    sends it in pieces (kFilmHeader, kFilmChunk). The devices render on
//    meanwhile, and T runs again from the start of this step.
//
// T starts with the frame's commit. In two cases, a film is due without waiting
// for T:
//
// - Every device has left the product. What they handed over last goes as the
//   product's last film, and the coordinator node can end the product.
// - A device is about to wait for passes. It hands its film over first. The
//   coordinator node may need just those passes to end the product. If the film
//   waited for T, every render node would wait with it.
//
// No device sends. A send may have to wait for the network, and a device that
// waits renders nothing. So a device only puts a request in a queue, and
// another thread sends it (include/umbra/network/service/outbox.h).
//
// Leaving. A render node leaves the run before its end when the coordinator
// node asks it to (kStop), when its own process is asked to stop, or when a
// device fails in a way that halts the render:
//
// 1. The feeds hand out no more passes.
// 2. Each device finishes the batch it holds.
// 3. The last partial film of each product goes.
// 4. The render node says that it leaves, and why (kBye).
//
// So no pass that it rendered is lost. The coordinator node hands out again the
// passes that came back in no film, and the run goes on.
//
// A render node also leaves when it cannot open the stage, when its products
// differ from those announced, or when it fails to sync or commit a frame. The
// kBye says whether the render node was asked to leave, has a problem or is of
// the other kind (protocol::LeaveCause). The coordinator node warns of every
// problem.
//
// Leaving before it is accepted. A process may be asked to stop while the
// render node still waits for the run, opens the stage, or waits to be
// accepted. It has rendered nothing yet, so it only says that it leaves (kBye).
// It does so at once, except while the stage opens. Opening the stage is one
// call that cannot be interrupted, and may take minutes. The render node then
// leaves as soon as the call returns, and does not wait to be accepted.
//
// After any kBye, the render node waits for the coordinator node to read it and
// close the connection, for kSilence at most. The wait takes that long when the
// coordinator node hangs, or still reads the scene's settings.
//
// A GPU that fails as it renders halts nothing while another device is left
// (include/umbra/device/pipeline/frame_render.h). The passes that only the GPU
// held are lost. The render node says which they are (kPassesLost), and the
// coordinator node hands them out again.
//
// Heartbeats. A machine that loses its power closes no connection, and the
// other end might notice only minutes later. So both ends send a heartbeat, a
// tiny message, every second, and hold the other lost after kSilence without a
// word (include/umbra/network/protocol/liveness.h). The render node's starts
// with the run, so the coordinator node hears it while a large stage opens. The
// coordinator node's starts once it has sent the run.
// Each heartbeat carries the time that the process waited on files. Once the
// render node is ready, it also carries the live figures of the devices, and
// how many passes they have finished of each product. So the coordinator node's
// progress moves between two films.
//
// Losing the coordinator node. The render node holds it lost when the
// connection closes. It does so too after kSilence without a message, counted
// from the run on. While the stage opens, the render node reads nothing. So it
// judges the silence only after that, once it has read what came meanwhile. Its
// run then ends (kCoordinatorNodeLost), and its caller frees the stage and the
// devices.
//
// Before the run, there is no silence to judge. The coordinator node first
// reads the scene's settings, which may take minutes, and sends nothing until
// it has them.
//
// Figures. A frame is over for the render node when the next is announced or
// the run ends (kEnd). The render node then sends what it measured of the frame
// (kFigures, include/umbra/network/protocol/render_node_figures.h): the times
// of the sync, the commit and the render, the waits of each device, and the
// state of the machine. A render node that is asked to leave sends them in its
// kBye. The coordinator node alone reports them.
//
// OpenUSD stays outside. The caller opens the stage, and this module sees it
// only as a NodeStage. So this module links no OpenUSD library, and a test can
// give it a stage that renders nothing.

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
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// The stage that a render node opened, which renders the frames of the run on
// the render node's devices. Each product takes its passes from the feeds that
// the service gave when the stage was opened. A frame goes through three steps:
// 1. The host syncs the frame, while the devices render the frame before.
// 2. The devices commit the frame.
// 3. The stage finishes the frame, once the devices have rendered it.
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
  // color configuration
  // (include/umbra/contract/stage_identity/stage_identity.h). The coordinator
  // node compares it with its own. Fails when a layer cannot be read.
  [[nodiscard]] virtual std::expected<contract::stage_identity::StageIdentity,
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

  // The bytes of the host copies of the frame synced last, the frame's
  // changes, by kind (contract::metric::KindsOf). The render node gives them
  // with its commit of the frame (kCommitted), so that the coordinator node
  // can name them when no device has room for the frame. Zeros by default, for
  // a stage that counts none.
  [[nodiscard]] virtual contract::metric::HeldByKind HostCopies() const {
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

  // Has the stage's devices make their programs ready, one after another,
  // before the first frame (include/umbra/device/pipeline/device.h). Gives the
  // time they took when a device compiled its programs, and none when none
  // did, as this default does for a stage whose devices have none. A device
  // that cannot make them ready fails again as it renders, and the stage
  // leaves it to fail there.
  [[nodiscard]] virtual std::optional<contract::metric::PhaseTime>
  CompilePrograms() {
    return std::nullopt;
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

// Opens the stage of `run`: its scene, a file, with its RenderSettings prim,
// whose products number their image tiles in its image tile order. The stage's
// products take their passes from `passes`, which outlives the stage.
using StageOpener =
    std::function<std::expected<std::unique_ptr<NodeStage>, base::core::Error>(
        const protocol::RunMessage& run,
        contract::pass::ProductPasses& passes)>;

// The render node, as it introduces itself once its stage is open. Its
// Link holds its machine's host name, which its hello gave.
struct RenderNode {
  // The devices its stage renders on, in their order. There is at least
  // one, and all are of one kind.
  std::vector<protocol::NodeDevice> devices;
  // How it came to the run. The coordinator node's own render node traces
  // the learning phase of each guided frame
  // (include/umbra/contract/pass/learning.h).
  protocol::NodeOrigin origin = protocol::NodeOrigin::kJoined;

  // The kind of the devices.
  [[nodiscard]] contract::metric::DeviceKind kind() const {
    UMBRA_ASSERT(!devices.empty(),
                 "umbra gives a render node a device at least, and refuses "
                 "--devices=none for one");
    return devices.front().kind;
  }
};

// How a render node's run ended.
enum class RunEnd : std::uint8_t {
  // The coordinator node ended it (kEnd): after its last frame, or before the
  // render node had joined, when no frame needed it.
  kRunEnded,
  // The coordinator node refused the render node, whose stage is not the same
  // as its own.
  kRefused,
  // The connection closed or failed before the run ended, or the coordinator
  // node was silent for kSilence.
  kCoordinatorNodeLost,
  // The render node could not go on. It could not open the stage, or sync or
  // render a frame. Or the coordinator node sent something it could not follow.
  // The render node has said why (kBye), unless the fault was the coordinator
  // node's.
  kFailed,
  // The render node left the run as it was asked to (kStop, or `leave`). It has
  // sent its partial films first, if it had rendered any.
  kLeft,
  // The run renders on the other kind of device. The render node has said so
  // (kBye), and opened no stage.
  kOtherKind,
};

// Serves the coordinator node of `link`, whose greetings are done, until its
// run ends. Opens the stage with `open`, renders every frame announced on
// `node`'s devices, and sends back the partial films. The render node's lines
// name it by the link's host. The parameters:
// - `clock` times the load, the film interval and the heartbeats;
// - `silence` times the coordinator node's silence, from the moment the run
//   arrives. It is a clock of its own, since a test steps `clock` past T at
//   will;
// - `leave`, once requested, makes the render node leave the run as kStop does,
//   or as the file's description says before it is accepted. SIGINT and SIGTERM
//   on `umbra join` request it.
//
// Logs at info as the render node joins and leaves. Logs at warning why the run
// ends early. Receives on the calling thread. The render runs on threads of its
// own, joined before ServeRun returns.
// NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
[[nodiscard]] RunEnd ServeRun(
    transport::Link& link, const RenderNode& node, const StageOpener& open,
    const protocol::Clock& clock = protocol::SteadyClock(),
    std::stop_token leave = {},
    const protocol::Clock& silence = protocol::SteadyClock());

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
