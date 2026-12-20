// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator node of a distributed render. The coordinator node
// orchestrates the render: it has no devices, runs no sync and holds no scene.
// It hands out the sample passes of each product frame to the render nodes. It
// folds the partial films they send back into one product film per product
// frame. Then it denoises and writes the render products. The render nodes open
// the stage themselves and render on their devices
// (include/umbra/network/service/render_node.h). The messages between the
// coordinator node and the render nodes are in
// include/umbra/network/protocol/protocol.h.
//
// Reading the stage. The coordinator node reads every frame's render settings
// without Hydra, and computes the stage identity. It closes the stage before
// it sends any render node the run. Its scene never sits beside a render
// node's in memory.
//
// Joining. Any number of render nodes take part in a run. Each one may join
// at any time, since the coordinator node listens for render nodes throughout
// the run. A render node joins in four steps:
//
// 1. The render node connects. The coordinator node sends it the run (kRun),
//    with the frame in progress.
// 2. The render node opens the stage itself, which may take minutes. Its
//    heartbeats come meanwhile, and keep it out of the run. Any other
//    message but kReady and kBye turns it away.
// 3. The render node joins (kReady) with the identity of the stage it opened.
//    The stage identity is the digest of each layer the stage used, and of its
//    color configuration (include/umbra/contract/provenance/stage_identity.h).
// 4. The coordinator node compares that identity with its own. It computed its
//    own as it read the stage, with payloads loaded, before closing it.
//    a. When the two are the same, the coordinator node accepts the render node
//       (kAccepted) and announces the current frame (kFrame). The render
//       node syncs the frame straight from the load, commits it, and asks
//       for passes, as every other render node does.
//    b. Otherwise the coordinator node refuses the render node (kRefused), and
//       says what differs. It warns, naming the render node and the
//       difference, and closes the connection. That render node would render
//       another scene. A film of its passes, folded with the others', would
//       be an image of neither scene.
//
// A render node that cannot open the stage leaves (kBye), and says why.
// The coordinator node warns of it as of a refusal. The greetings refuse a
// render node of another build before any of this
// (include/umbra/network/transport/transport.h). The coordinator node's log
// lines name a render node by the number its welcome gave it, and by the
// host its hello named: "render node 2 (render-02)".
//
// Handing out passes. Each product frame keeps a ledger of where each of
// its passes is (include/umbra/contract/pass/pass_ledger.h). A pass is not yet
// handed out, held by a render node, returned, or folded. A render node asks
// for passes while it holds fewer passes, not yet taken by a device, than it
// has devices that fit the frame (kCommitted). The coordinator node answers the
// requests in the order they come, whichever render node asks. The answer is a
// block of passes of the oldest product of the current frame that has passes to
// hand out:
//
// - a range of consecutive passes, returned passes first;
// - as many passes as the render node renders in T at its rate on that
//   product;
// - at least one pass, and at most the passes left.
//
// The coordinator node keeps no pass for any render node, slow or fast. A
// product whose passes are all handed out holds up no request. The devices move
// on to the next product while the last films of the first arrive.
//
// When the frame has no pass left to hand out, the request waits. Two events
// answer it: a render node holding passes is lost and its passes return, or
// the next frame is announced. Once every pass of a product is folded, no
// pass of it can return. The coordinator node then sends every render node an
// empty block of that product. The empty block ends that product alone on
// the render node. A render node that joins later receives the empty block
// when it first asks. A device that waits for passes sends what it rendered
// at once (include/umbra/network/service/render_node.h). The end of a product
// thus waits only for its last batches.
//
// The size of a block. A block keeps its render node busy for about one film
// interval T. Each render node has its own T, which the coordinator node
// chooses from what the render node's films cost it. T is the shortest interval
// that keeps every render node's films within a share of the coordinator node's
// time, from 1 s to 60 s (include/umbra/coordinator/run/film_interval.h). The
// coordinator node sends T with each block.
//
// The coordinator node measures a rate r per render node and product, in passes
// per second, from the partial films the render node sends about every T. The
// rate is the passes of a film over the time since the render node's last
// film of the product frame, or since its first block of it. A block holds
//
//   b = r · T
//
// passes. For example, at r = 4 passes/s and T = 5 s, a block holds 20
// passes. A slow render node thus takes few passes. When the passes run out,
// no render node holds more than about T of work. The tail of a frame stays
// within about T, plus the error of the rate on the last block.
//
// A product frame starts from the rate of the same product at the frame
// before, since frames of one shot render at much the same rate. A render
// node that has sent no film of the product yet has no rate. Its first block
// holds one pass per device that fits the frame, as its kCommitted says.
// Every such device starts on its pass at once.
//
// Folding films. Folding the partial films, in any order, gives the image
// that one render node rendering every pass would give. A partial film holds
// each pixel's count of samples. For each render var, it holds the running
// mean of the passes of its pass ranges. A pass computes the same on any
// device. So the coordinator node folds the films into the product film as they
// arrive, each pixel weighted by its counts. The result is the mean of every
// pass rendered, up to the rounding of the merge.
//
// Each product holds one product film for the whole run. The product film
// holds two buffers, reserved at the start for the product's largest frame.
// The partial films fold into it chunk by chunk. A render node sends a film
// only once the coordinator node grants it, one film at a time per product
// (include/umbra/contract/film/product_film.h). A product frame is done once
// its product film holds every pass. A film that would fold a pass a second
// time fails the run.
//
// The product's file records how the camera saw the frame, as worldToCamera
// and worldToNDC. The first render node to commit the frame gives both
// (kCommitted). The coordinator node holds no scene, so it evaluates no camera.
//
// Frames one after another. Frame N+1 renders while frame N is written
// (docs/adr/0036-frames-render-one-after-another.md):
//
// 1. Once every product of frame N is done, the coordinator node announces
//    frame N+1 (kFrame), with its products' paths.
// 2. A thread of its own denoises and writes frame N from its films, while
//    frame N+1 renders.
// 3. Until that write ends, the current buffer of each product film holds the
//    final film of frame N. The coordinator node grants no film of N+1 of that
//    product (kFilmSend), so the folds of N+1 wait.
// 4. When the write ends, both buffers of the product film belong to N+1.
//
// The wait is rare. A render node sends its first film of N+1 only once it
// has rendered some of N+1.
//
//   folds    N ──────────┐ N+1 ─────────────┐ N+2 …
//   write                └ denoise, write N ┘ └ denoise, write N+1
//
// Display and progress. Both follow the render from the coordinator node's side
// alone, and ask nothing of a render node. The display shows the product
// film of one product frame at a time. It shows the oldest product frame of
// the frame that is not yet whole, in the products' order:
//
// - The display of a product frame begins when the product frame's turn
//   comes.
// - It updates each time a film of the product frame folds. The coordinator
//   node reads the product film between two folds.
// - It ends once the product film holds every pass.
//
// Each product frame's "Rendering <file>" line counts the passes folded. It
// adds the passes that the render nodes' heartbeats report finished, and
// that no folded film holds yet
// (include/umbra/coordinator/run/product_progress.h). The line thus moves every
// second between two films. The lines show in the same order as the display.
//
// Figures. A render node sends its figures of a frame once the frame is over
// for it (include/umbra/network/protocol/render_node_figures.h). That happens
// as the next frame is announced, or as the run ends. The coordinator node
// keeps them. It reports the frame once the frame's products are written and
// every render node that rendered it has sent its figures or is gone. The
// report is the frame's summary line at info, and its hints. The request's
// `frame_ended` writes it as the frame's `stats.<frame>.json`
// (include/umbra/coordinator/run/frame_report.h). After kEnd, the coordinator
// node waits for the last frame's figures, at most kSilence of its clock. Then
// it closes the connections.
//
// Losses and leaving. The coordinator node loses a render node in four cases:
//
// - the render node's connection closes or fails;
// - the render node is silent for kSilence
//   (include/umbra/network/protocol/liveness.h);
// - a send to the render node makes no progress for kSilence;
// - a message of the render node does not decode, a film of it does not fit
//   its product, or a film or a loss names a pass that is not its to name.
//
// The coordinator node warns of the last case. A malformed message thus costs
// its sender, not the run. A thread of the coordinator node's own sends every
// render node a heartbeat each second, whatever the rest of the coordinator
// node is doing. The coordinator node does not watch a render node's films. A
// render node that is heard is alive. A device that fails makes its render node
// leave, unless it is a GPU that sits out: the passes the GPU lost return
// (kPassesLost). A slow render node is waited for, however long its first pass.
//
// When the coordinator node loses a render node, it closes the connection.
// Every pass the render node held returns, to be handed out again first. A film
// of that render node that arrives is discarded, and the product film stays
// intact. The render node's finished, unsent passes leave the progress.
//
// A render node leaves (kBye) when it is asked to stop, or when its device
// fails. It sends its films first, so only the passes that no film holds
// return. The run goes on, and the coordinator node warns of a failure. When no
// render node is left, a run with a cluster waits for another to join. A run
// without a cluster fails. The coordinator node waits for the first render node
// as long as it takes. A run without a cluster stops waiting once the render
// node it counts on is gone (RunRequest::awaited).
//
// Checkpoints, suspend, cancel and resume. The coordinator node writes its
// run's checkpoint (include/umbra/coordinator/checkpoint/checkpoint.h) from
// what it holds. That is each product film's current buffer, with the passes
// folded into it, read between two folds. The coordinator node asks no render
// node for a copy, and sends none a message for it. Frames render one after
// another, so the checkpoint holds one frame, the current one. A periodic
// checkpoint that falls due while the frame before is written waits for that
// write to end. Every frame is thus either in its files or in the checkpoint.
//
// - Suspend. A suspend (RunControl) stops the handing out of blocks, and asks
//   every render node to stop (kStop). Each render node sends its films and
//   leaves (kBye). Once every film is folded, or its render node lost, the
//   coordinator node writes the checkpoint. The run ends suspended, and says
//   that the same command resumes it.
// - Cancel. A first interrupt only asks for a second, which confirms the
//   cancel (include/umbra/coordinator/run/cancel_confirmation.h). The cancel
//   ends the run (kEnd) at once, and deletes the checkpoint. A run that
//   completes deletes it too.
// - Loss. A run without a cluster that loses its last render node writes the
//   checkpoint before it fails, so that it can resume.
// - Resume. A resumed run starts at the checkpoint's frame. Each product
//   frame starts from the checkpoint's film. Its ledger hands out only the
//   passes that the film lacks. The render nodes, their number and the
//   cluster may differ from the first run's, since a pass computes the same
//   on any render node.
//
//   render ──suspend──► kStop to all ─► films fold, all leave ─► checkpoint
//      │
//      ├──cancel──► kEnd, close ─► checkpoint deleted
//      └──last render node lost, no cluster──► checkpoint ─► error

#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The hook called as a frame's write starts, with the frame's number in the
// run. It runs on the thread that writes the frame, before that thread
// denoises and writes the frame's products. While the hook waits, it holds
// the write, and with it the films of the frame's products.
using FrameWriting = std::function<void(base::quantity::FrameIndex frame)>;

// The hook called with the report of each frame, on the coordinator node's
// thread. The coordinator node calls it once the frame is over and every
// product of the frame is in its file, in the order of the frames. The frame's
// `stats.<frame>.json` is written from the report. A frame that cannot be
// written gets no call.
using FrameEnded = std::function<void(const FrameReport& report)>;

// Whether the render node that a run without a cluster counts on may still
// join the run. The run's command started that render node.
enum class Awaited : std::uint8_t {
  // The render node runs. It may be opening the stage, which takes as long
  // as it takes.
  kMayJoin,
  // The render node has ended. No render node will join the run.
  kGone,
};

// The question a run without a cluster asks while no render node is in the
// run or joining it. The coordinator node asks it on its own thread, once a
// round. A run whose answer is kGone fails, and says so. It does not wait
// for a render node that will never come.
using RenderNodeAwaited = std::function<Awaited()>;

// Whether render nodes may join a run from a cluster (--cluster).
enum class Cluster : std::uint8_t {
  // No. Once the last render node is lost or leaves, the run fails.
  kNo,
  // Yes. Once the last render node is lost or leaves, the run waits for
  // another to join.
  kYes,
};

// Whether a run starts anew or resumes from its checkpoint.
enum class RunStart : std::uint8_t {
  // The run starts anew, and writes over a checkpoint written before.
  kNew,
  // The run resumes from the checkpoint in its run directory.
  kResume,
};

// How often a run writes its checkpoint while it renders. A crash, an OOM
// kill or a power cut loses at most this much of the render. The interval
// is fixed, so every run has a checkpoint that a user need not know of
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
inline constexpr std::chrono::minutes kCheckpointInterval{15};

// Where and how often a run writes its checkpoint, and whether the run
// resumes from it (include/umbra/coordinator/checkpoint/checkpoint_file.h).
struct RunCheckpoints {
  // The checkpoint's file: `checkpoint` in the run directory.
  std::string path;
  // How often the run writes a checkpoint while it renders, by the coordinator
  // node's clock. umbra always uses kCheckpointInterval. The tests shorten it.
  std::chrono::duration<double> interval = kCheckpointInterval;
  // The build of umbra, which the checkpoint records of its run. The
  // coordinator node supplies the rest of the run's identity.
  base::core::Build build;
  // Whether the run resumes from the checkpoint at `path`.
  RunStart start = RunStart::kNew;
};

// What a run renders, and the hooks that follow it.
struct RunRequest {
  // The scene's file. Every render node opens it by the same path.
  std::string scene;
  // The path of the RenderSettings prim to render with. Empty means the
  // stage's renderSettingsPrimPath.
  std::string settings;
  // The directory that the products' relative files resolve against.
  // Empty means the current directory.
  std::string directory;
  // The time code of each frame, in the order the frames render. An empty
  // optional means the default time. The vector holds at least one frame.
  std::vector<std::optional<base::quantity::TimeCode>> time_codes;
  // What shows the products while they render, or null for nothing. See
  // "Display and progress" above.
  image::Display* UMBRA_NULLABLE display = nullptr;
  // Called as each frame's write starts, when set. umbra sets none. It is the
  // tests' seam: a test holds a frame's write to see the next frame's folds
  // wait for their films. Nothing else outside the run can reach that moment,
  // since the write runs on its own thread and takes as long as it takes.
  FrameWriting writing;
  // Called with each frame's report, when set.
  FrameEnded frame_ended;
  // Whether render nodes may join from a cluster. See Cluster.
  Cluster cluster = Cluster::kNo;
  // Where and how often the run writes its checkpoint, and whether it
  // resumes from it. An empty optional writes no checkpoint. umbra never
  // asks for that: only the tests' runs that need no checkpoint do.
  std::optional<RunCheckpoints> checkpoints = std::nullopt;
  // What asks the run to suspend or cancel, or null for nothing. It outlives
  // the run. The run requests the cancel in it once a second interrupt confirms
  // the first (include/umbra/coordinator/run/cancel_confirmation.h).
  checkpoint::RunControl* UMBRA_NULLABLE control = nullptr;
  // Whether the render node that a run without a cluster counts on may still
  // join, when set. `umbra render` answers for the render node it forks, which
  // may end before it joins. Unset, a render node may always join.
  RenderNodeAwaited awaited = nullptr;
};

// What the coordinator node folded of one product frame.
struct ProductFrameFigures {
  // The product's file.
  std::string file;
  // The frame's number in the run, and the product's index in the
  // RenderSettings' order.
  base::quantity::FrameIndex frame;
  base::quantity::ProductIndex product;
  // The passes folded, each once. They are every pass of the product.
  contract::film::PassRanges folded;
  // The sum of the passes that the folded films held. It equals folded's
  // count when no pass was folded twice.
  base::quantity::PassCount passes_folded;
  contract::film::PartialFilmCount films;  // The partial films folded.
};

// What the coordinator node keeps over the run of a render node that took part
// in it. Each frame's report holds the render node's figures of that frame.
struct RenderNodeRun {
  // The render node's number in the run, from 1. The log names the render
  // node by it.
  base::identity::RenderNodeId number = base::identity::kNoRenderNode;
  // Its host, as its hello named it, and its devices, as it joined with them.
  base::identity::HostName host;
  std::vector<network::protocol::NodeDevice> devices;
  // How long the render node took to open the stage.
  std::chrono::nanoseconds load_time{};
  // The render node's commit of each frame, in frame order: whether each
  // device fit the frame, and the memory each device held.
  std::vector<network::protocol::CommittedFrame> commits;
  // Why the render node took no part in the rest of the run, when it was
  // lost or left before the end. Empty when it stayed to the end.
  std::string gone;
};

// A render node that took no part in the run. It was refused, or could not
// open the stage.
struct TurnedAway {
  // The render node's number in the run.
  base::identity::RenderNodeId number = base::identity::kNoRenderNode;
  // The render node's host, as its hello named it. Empty when the hello
  // named none.
  base::identity::HostName host;
  // Why it took no part, as both ends warned of it.
  std::string reason;
};

// What a run did.
struct RunFigures {
  // Every product frame, frame after frame, and each frame's products in
  // their order.
  std::vector<ProductFrameFigures> products;
  // The render nodes that joined, in the order they joined.
  std::vector<RenderNodeRun> render_nodes;
  // The report of every frame, in frame order.
  std::vector<FrameReport> frames;
  // The render nodes refused or unable to open the stage, in the order the
  // coordinator node turned them away.
  std::vector<TurnedAway> turned_away;
  // The bytes reserved for the product film of each product, by product
  // index. Each is twice the film of the product's largest frame.
  std::vector<base::quantity::Bytes> film_bytes;
  // How the run stopped before its last frame. kNone means it completed.
  // kSuspend means it was suspended, with its checkpoint written. kCancel
  // means it was cancelled.
  checkpoint::RunStop stopped = checkpoint::RunStop::kNone;
  // The checkpoints written.
  contract::metric::CheckpointStatistics checkpoints;
};

// Runs `request`'s render with the render nodes that connect to `listener`.
// The file's description explains each part:
//
// 1. Open the stage as a render node does, and compute its identity. Read
//    the settings at every frame, and reserve the product films. Log the
//    memory at info.
// 2. Frame by frame, announce the frame, hand out its passes and fold the
//    films. Denoise and write the frame's products while the next frame
//    renders. Call the request's `writing`, when set, as each write starts.
// 3. Accept or refuse the render nodes as they join, throughout the run.
// 4. End the run (kEnd) once the last frame is written.
//
// With checkpoints, a resumed run starts at its checkpoint's frame. Each of
// its products starts from the checkpoint's film. A run that does not resume
// writes its checkpoint every interval. The rest follows "Checkpoints,
// suspend, cancel and resume" above:
//
// - a run asked to suspend writes the checkpoint and ends;
// - a run that completes or is cancelled deletes the checkpoint;
// - a run without a cluster that loses its last render node writes the
//   checkpoint, and then fails.
//
// A frame that cannot be denoised or written fails the run with that error,
// as soon as the write fails. The run gives up the frame after it. It writes
// the checkpoint of the frame that failed first, so that it resumes there.
//
// A frame may fit no device of any render node in the run: every render
// node committed it and sat it out. That frame fails the run with
// kResourceExhausted, naming the frame. The run does not wait for passes
// that no render node asks for. A render node still joining puts the
// failure off, since it may fit the frame.
//
// `clock` times the films' rates and costs, the render nodes' liveness and
// the checkpoints' interval. The function logs:
//
// - at debug, each render node's T as it changes;
// - at info, each render node that joins or leaves, and each product
//   written;
// - at warning, each render node that is refused, cannot open the stage, is
//   lost, or leaves for a failure.
//
// It fails with:
//
// - the error of reading the stage or its settings, as ProductsOf fails
//   (include/umbra/coordinator/run/products.h);
// - kOutOfRange, when the films cannot be reserved;
// - kUnavailable, when the listener fails, or when the last render node is
//   lost or leaves without a cluster;
// - kUnavailable too, when the render node awaited without a cluster is gone
//   before it joined (RunRequest::awaited), or is lost before it joined;
// - kFailedPrecondition, and only then, when the checkpoint to resume from
//   cannot be resumed. The message is "the checkpoint cannot be resumed:
//   <why>". The checkpoint cannot be read, is of another run, or holds
//   products that are not the scene's;
// - the error of the denoise, of a write or of the checkpoint.
[[nodiscard]] std::expected<RunFigures, base::core::Error> Coordinate(
    network::transport::Listener& listener, const RunRequest& request,
    const network::protocol::Clock& clock = network::protocol::SteadyClock());

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
