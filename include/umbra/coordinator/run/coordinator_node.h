// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator node: the process of umbra that directs a render, and renders
// nothing itself. It is `umbra render`. This file owns what the coordinator
// node does in a run, what a frame in progress is, and what it is to suspend a
// run.
//
// The problem. An image is the average of many samples of every pixel, and
// several machines can each render some of them
// (include/umbra/network/service/render_node.h). Something has to say who
// renders which samples, so that none is left out and none counts twice.
// Something has to add the results up and write the image. And a machine may
// fail half way, which must neither spoil the image nor end the render.
//
// The solution. One process does all of this, for a run: one `umbra render`
// over its frames. It works with these things:
//
// - A render product is one image file of a frame, and a frame may have
//   several. A product frame is one product of one frame.
// - A sample pass is one sample of every pixel of a product frame
//   (include/umbra/contract/pass/pass_counter.h). A product of 64 samples per
//   pixel has 64 passes. A block is a range of passes, handed to one render
//   node (include/umbra/contract/pass/blocks.h).
// - A partial film is the mean, for each pixel, of the passes that a render
//   node rendered since its last one. The coordinator node folds each into the
//   product film, which holds the mean of all of them
//   (include/umbra/contract/film/product_film.h).
//
// The run, step by step:
//
// 1. The coordinator node starts to listen for render nodes. It opens the
//    scene, which is one or more files. An open scene is a stage. From the
//    stage, it reads the render settings of every frame, and computes the stage
//    identity, which tells whether two processes opened the same scene
//    (include/umbra/contract/provenance/stage_identity.h). Then it closes the
//    stage. So its memory never holds a stage beside that of a render node on
//    the same machine.
// 2. It reserves the memory of the product films, for the largest frame of each
//    product.
// 3. It announces a frame (kFrame), hands out the passes, and folds the partial
//    films. This frame is the frame in progress: started, and not finished.
//    There is one at a time.
// 4. Once every pass is folded, it denoises the products of the frame and
//    writes their files. To denoise is to take away the grain that few samples
//    leave in an image (include/umbra/coordinator/image/denoiser.h). Meanwhile
//    it goes on with the next frame, from step 3.
// 5. After the last write, it ends the run for the render nodes (kEnd).
//
// A name such as kFrame is a kind of message.
// include/umbra/network/protocol/protocol.h draws the whole exchange.
//
// Joining. A render node may join at any time of the run, and starts with the
// frame in progress:
//
// 1. The render node connects, and the two greet each other. A render node of
//    another build of umbra is refused here
//    (include/umbra/network/transport/transport.h).
// 2. The coordinator node sends it the run (kRun): the scene's path, the
//    settings, the kind of device that the run renders on, and the frames. A
//    render node of the other kind says so and leaves (kBye). It is neither
//    refused nor lost, and it waits for the next run.
// 3. The render node opens the stage, which may take minutes. It sends
//    heartbeats meanwhile, so it is not taken for lost. So does the coordinator
//    node, from the run on. The coordinator node warns of a render node that is
//    still opening the stage after 30 s, and ever more rarely after that. The
//    run waits for that render node all the same
//    (src/coordinator/run/members.h).
// 4. The render node says that it is ready, with the identity of the stage that
//    it opened (kReady).
// 5. The coordinator node compares the identity with its own. If they are
//    equal, it accepts the render node (kAccepted) and announces the frame. If
//    not, it refuses it (kRefused), and warns of what differs. That render node
//    would render another scene, and the average of two scenes is an image of
//    neither.
//
// A render node that cannot open the stage says why and leaves (kBye). One that
// is asked to stop before it is accepted leaves in the same way. The log
// names a render node by its number in the run and its host: "render node 2
// (render-02)".
//
// Handing out passes. A ledger for each product frame says where each pass is:
// not handed out, held by a render node, returned or folded
// (include/umbra/contract/pass/pass_ledger.h). A render node asks for passes
// before its devices run out. The coordinator node answers with a block of the
// first product of the frame that has passes to hand out. Passes that came back
// from a lost render node go first. When the frame has none left, the request
// waits for passes to come back. If the frame ends first, the request is
// dropped, and the render node asks anew in the next frame.
//
// The size of a block. A block keeps its render node busy for about T, the film
// interval, from 1 s to 60 s. T is also how often the render node sends a
// partial film, and the coordinator node chooses it for each render node
// (include/umbra/coordinator/run/film_interval.h). It measures from the films
// how many passes per second the render node renders of the product, its rate
// r. A block holds
//
//   b = r · T
//
// passes, rounded down, and at least 1. At 4 passes per second and a T of 5 s,
// that is 20 passes. The next frame starts from the rate of this one, since
// frames that follow each other render at much the same rate. Without a rate, a
// block holds one pass for each device whose memory has room for the frame.
//
// The tail of a frame. At the end of a frame, some render nodes have no passes
// left, and wait while the others finish theirs. Say that A renders 8 passes
// per second and B renders 1. If each got a last block of 32 passes at the same
// moment, A would be done after 4 s, and B after 32 s. A would stand still for
// 28 s. With blocks for T = 4 s, A gets 32 passes and B gets 4, and both take 4
// s. So the wait at the end of a frame stays within about T, as far as the rate
// is right.
//
// Folding. The product film holds the mean of every pass folded, whatever the
// order in which the films come, up to float rounding. A pass computes the same
// on any device. So the image is the one that a single render node would give.
// Once every pass of a product is folded, none can come back. The coordinator
// node then sends every render node an empty block, which ends the product
// there.
//
// The files record how the camera sees the frame, as the matrices worldToCamera
// and worldToNDC. The coordinator node has no scene and no camera. It takes
// them from the first render node that commits the frame, which is to load it
// into its devices (kCommitted).
//
// Writing while the next frame renders. To denoise and write a frame takes
// time, and no device needs to wait for it
// (docs/adr/0036-frames-render-one-after-another.md). A thread of its own
// writes frame 0 while frame 1 renders:
//
//   render   │ frame 0         │ frame 1             │ frame 2 …
//   write                      │ frame 0  │          │ frame 1  │
//                                         ▲
//                                         the films of frame 1 fold from here
//
// The write reads frame 0 from the product films. So a film of frame 1 waits
// until its product is written. The wait is rare: the first films of frame 1
// come only once some of it has rendered.
//
// Losses. The coordinator node holds a render node lost when:
//
// - its connection closes or fails;
// - nothing came from it for more than 5 s, or nothing that goes to it moved
//   for as long (include/umbra/network/protocol/liveness.h);
// - it sends something that makes no sense: a message that does not decode, a
//   film that does not fit its product, or a pass that is not its own.
//
// It then closes the connection, drops the film that was arriving, and hands
// out again every pass that the render node held. The passes in films already
// folded stay. So a loss costs time, and no pass. A render node that is only
// slow is never lost: it is heard, and the run waits for it.
//
// A render node may also leave (kBye). It was asked to stop, or it has a
// problem and cannot go on (network::protocol::LeaveCause). The coordinator
// node warns of every leave for a problem. The films of what the render node
// rendered come first, and only the passes in no film come back. When a GPU
// fails and the render node goes on without it, the passes that the GPU lost
// come back (kPassesLost).
//
// With no render node left, a run of a cluster (--cluster) waits for another of
// its kind of device to join. A run without one fails.
//
// Checkpoints. A checkpoint is a file from which one frame can go on after the
// process has ended (include/umbra/coordinator/checkpoint/checkpoint.h). The
// coordinator node has all that it needs: the product films, and which passes
// they hold. It writes that of the frame in progress every 15 minutes. It waits
// for the write of the frame before, so that frame is in its files by then.
// After a crash, the run resumes from the last checkpoint, and renders again
// what came since. A crash in its first 15 minutes leaves none, and it starts
// over.
//
// Stopping at a pass. A long render is worth a look before it is paid for in
// full. With --to-pass (RunRequest::to_pass), every frame stops at that pass
// (docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md). Say that the
// products have 1024 passes, and that the run stops at 64:
//
//   pass       0      64                     1024
//   frame 1    ███████ · · · · · · · · · · · ·    █ rendered now
//   frame 2    ███████ · · · · · · · · · · · ·    · left for later
//
// Each frame gets its checkpoint, and then its images, made of the 64 passes.
// They have the names of the final images, and more grain. A run without the
// option then goes on from the checkpoints. It renders passes 64 to 1023 of
// each frame, and replaces the images. A product with 64 passes or fewer ends
// at its own last pass, and a frame whose products all do is finished. What a
// run finds on the disk decides what is left to do of each frame
// (src/coordinator/run/run_start.h).
//
// Suspend. To suspend a run is to stop it so that it can be resumed. SIGTERM or
// Ctrl-Z asks for it:
//
// 1. The coordinator node hands out no more blocks, and asks every render node
//    to stop (kStop).
// 2. Each render node finishes the passes that its devices are on, sends its
//    films and leaves.
// 3. Once every render node has left or is lost, the coordinator node writes
//    the checkpoint of the frame in progress.
// 4. It then writes the images of that frame, made of the passes so far. A
//    product without a pass gets none. An image that cannot be written gives a
//    warning, since the checkpoint has everything already.
//
// So a suspend loses nothing, unless a render node is lost on the way. The same
// command resumes the run. It skips the frames that are finished, and goes on
// with each of the others from its checkpoint, if it has one. It hands out only
// the passes that the checkpoint lacks, to any render nodes of the run's kind
// of device. It refuses to go on if the kind, a layer of the scene or the color
// configuration has changed (include/umbra/coordinator/checkpoint/resume.h). It
// does not notice a changed texture, nor a changed file that the configuration
// names, since the coordinator node's checkpoint records neither. Three other
// things end a run early:
//
// - A cancel, two Ctrl-C (include/umbra/coordinator/run/cancel_confirmation.h).
//   The coordinator node gives up what it rendered of the frame in progress
//   since its last checkpoint, and ends the run (kEnd). It writes nothing of
//   that frame and deletes nothing. So the same command goes on from the last
//   checkpoint, as after a crash.
// - The loss of the last render node, in a run without a cluster. The
//   coordinator node writes the checkpoint, and the run fails.
// - A frame that cannot be denoised or written. The coordinator node writes the
//   checkpoint of that frame, and the run fails.
//
// In every case, a write under way ends first. The frame before is then in its
// files, or the run fails for it. If the last frame is already whole when a
// suspend or a cancel is asked, the run completes instead.
//
// What the user sees. The display shows the first product frame that is not
// whole, anew after each fold (src/coordinator/run/film_display.h). A progress
// line counts its passes (include/umbra/coordinator/run/product_progress.h).
// Each frame ends with a report (include/umbra/coordinator/run/frame_report.h),
// and the run with a map of who rendered what
// (include/umbra/coordinator/run/cluster_map.h).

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
#include "umbra/contract/metric/device_kind.h"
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

// Called as the write of a frame starts, with the frame's number in the run. It
// runs on the thread that writes the frame, before anything of the frame is
// denoised or written. While the hook waits, so do the write and the films of
// the next frame.
using FrameWriting = std::function<void(base::quantity::FrameIndex frame)>;

// Called with the report of each frame, in the order of the frames, on the
// coordinator node's thread. The frame is over by then, and each of its
// products is in its file. The frame's `stats.<frame>.json` is written from the
// report. A frame that cannot be written, or that is left unfinished, gets no
// call.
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

// What a run without a cluster asks while it has no render node, in the run or
// joining. The coordinator node asks it on its own thread, once per round. When
// the answer is kGone, the run fails and says so, rather than wait for a render
// node that never comes.
using RenderNodeAwaited = std::function<Awaited()>;

// Whether render nodes may join a run from a cluster (--cluster).
enum class Cluster : std::uint8_t {
  // No. Once the last render node is lost or leaves, the run fails.
  kNo,
  // Yes. Once the last render node is lost or leaves, the run waits for
  // another to join.
  kYes,
};

// Whether a run starts anew or resumes from its checkpoints.
enum class RunStart : std::uint8_t {
  // The run starts anew, and renders every frame from its first pass.
  kNew,
  // The run resumes from the checkpoints in its run directory.
  kResume,
};

// How often a run writes the checkpoint of its frame while it renders. So a
// crash, an OOM kill (Linux ends the process for want of memory) or a power cut
// loses about this much of the render. It can be somewhat more, since a
// checkpoint waits for the write of the frame before, and takes time to write
// itself. The user cannot change the interval
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
inline constexpr std::chrono::minutes kCheckpointInterval{15};

// How often a run writes its checkpoints, and whether it resumes from those
// that its run directory holds (RunRequest::directory). Each frame has a file
// of its own there (directory::CheckpointFileName).
struct RunCheckpoints {
  // How often the run writes a checkpoint while it renders, by the coordinator
  // node's clock. umbra always uses kCheckpointInterval. The tests shorten it.
  std::chrono::duration<double> interval = kCheckpointInterval;
  // The build of umbra, which the checkpoint records of its run. The
  // coordinator node supplies the rest of the run's identity.
  base::core::Build build;
  // Whether the run resumes from the checkpoints in its run directory.
  RunStart start = RunStart::kNew;
};

// What a run renders, and the hooks that follow it.
struct RunRequest {
  // The scene's file. Every render node opens it by the same path.
  std::string scene;
  // The path of the RenderSettings prim to render with. Empty means the
  // stage's renderSettingsPrimPath.
  std::string settings;
  // The kind of device that every render node of the run renders on
  // (include/umbra/contract/metric/device_kind.h). A render node of the other
  // kind takes no part. A run never changes its kind, and a checkpoint resumes
  // only on the kind it was rendered on.
  contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu;
  // The names of the usable GPUs of this machine that a run on CPU devices
  // leaves idle, for the idle-gpu hint. Empty for a run on GPUs, and for one
  // without devices of its own, which does not look at its machine.
  std::vector<std::string> idle_gpus;
  // The run directory, which the products' files start from. Empty means the
  // current directory.
  std::string directory;
  // The time code of each frame, in the order the frames render. An empty
  // optional means the default time. The vector holds at least one frame.
  std::vector<std::optional<base::quantity::TimeCode>> time_codes;
  // How many passes to render of each product before the run goes on to the
  // next frame (--to-pass), at least 1. A product with no more samples per
  // pixel than that is finished. An empty optional renders every pass.
  std::optional<base::quantity::PassCount> to_pass = std::nullopt;
  // What shows the products while they render, or null for nothing.
  image::Display* UMBRA_NULLABLE display = nullptr;
  // Called as each frame's write starts, when set. umbra sets none: it is for
  // the tests. A test uses it to hold a write back, and sees the films of the
  // next frame wait.
  FrameWriting writing;
  // Called with each frame's report, when set.
  FrameEnded frame_ended;
  // Whether render nodes may join from a cluster. See Cluster.
  Cluster cluster = Cluster::kNo;
  // How often the run writes its checkpoints, and whether it resumes from
  // those of its run directory. An empty optional writes no checkpoint. umbra
  // never asks for that: only the tests' runs that need no checkpoint do.
  std::optional<RunCheckpoints> checkpoints = std::nullopt;
  // What asks the run to suspend or cancel, or null for nothing. It outlives
  // the run. The run requests the cancel in it once a second interrupt confirms
  // the first (include/umbra/coordinator/run/cancel_confirmation.h).
  checkpoint::RunControl* UMBRA_NULLABLE control = nullptr;
  // Whether the render node that a run without a cluster counts on may still
  // join. `umbra render` answers for the render node that it starts, which may
  // end before it joins. When this is not set, a render node may always join.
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
  // The passes folded. They are every pass of the product, unless the run
  // stopped the frame at an earlier one.
  contract::film::PassRanges folded;
  // The number of passes in `folded`.
  base::quantity::PassCount passes_folded;
  contract::film::PartialFilmCount films;  // The partial films folded.
};

// What the coordinator node keeps of a render node that took part in the run.
// The render node's figures of each frame are in that frame's report.
struct RenderNodeRun {
  // The render node's number in the run, from 1. The log names the render
  // node by it.
  base::identity::RenderNodeId number = base::identity::kNoRenderNode;
  // Its host, as its hello named it, and its devices, as it joined with them.
  base::identity::HostName host;
  std::vector<network::protocol::NodeDevice> devices;
  // How long the render node took to open the stage.
  std::chrono::nanoseconds load_time{};
  // The render node's commit of each frame, in frame order: which devices had
  // room for the frame, and the memory that each held.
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
  // The report of every frame that the run wrote, in frame order.
  std::vector<FrameReport> frames;
  // How many frames are left unfinished when the run stops at a pass
  // (RunRequest::to_pass). Each has its checkpoint, and its images so far.
  base::quantity::FrameCount unfinished;
  // The render nodes refused or unable to open the stage, in the order the
  // coordinator node turned them away.
  std::vector<TurnedAway> turned_away;
  // The bytes reserved for the product film of each product, by product
  // index. Each is twice the film of the product's largest frame.
  std::vector<base::quantity::Bytes> film_bytes;
  // How the run stopped before its last frame. kNone means that it went through
  // every frame, and completed unless some are `unfinished`. kSuspend means
  // that it was suspended with its checkpoint written, and kCancel that it was
  // cancelled.
  checkpoint::RunStop stopped = checkpoint::RunStop::kNone;
  // The checkpoints written.
  contract::metric::CheckpointStatistics checkpoints;
};

// Runs the render of `request` with the render nodes that connect to
// `listener`, as the file's description says. Returns once the run has
// completed, or has stopped because it was asked to.
//
// A frame may have no device to render it: every render node in the run
// committed the frame, and each of its devices lacked the memory. Then no
// render node asks for passes, and the run would wait forever. So the run fails
// and names the frame. While a render node is joining, the run waits for it,
// since it may have room.
//
// When a frame cannot be denoised or written, the run fails as soon as the
// write does, and gives up the frame that renders meanwhile. The checkpoint
// holds the frame that failed, so the run resumes there.
//
// `clock` times the films, the silence of the render nodes, their slow stages
// and the interval of the checkpoints. The function logs:
//
// - at debug, each T that changes;
// - at info, each render node that joins, or leaves as it was asked to, and
//   each product written;
// - at warning, each render node that is refused, cannot open the stage, is
//   lost, leaves for a problem, or is slow to open the stage.
//
// It fails with:
//
// - the error of opening the stage or reading its settings (ProductsOf,
//   include/umbra/coordinator/run/products.h);
// - kOutOfRange, when the memory of the product films cannot be had;
// - kResourceExhausted, when no device has room for a frame;
// - kUnavailable, when the listener fails, or when a run without a cluster has
//   no render node left: the last one is lost or left, or the one it waits for
//   is gone (RunRequest::awaited) or lost;
// - kFailedPrecondition, and only then, when a checkpoint cannot be resumed.
//   It cannot be read, is of another run, or holds products that are not the
//   scene's. The message is "the checkpoint cannot be resumed: <why>";
// - the error of the denoise, of a write or of the checkpoint.
[[nodiscard]] std::expected<RunFigures, base::core::Error> Coordinate(
    network::transport::Listener& listener, const RunRequest& request,
    const network::protocol::Clock& clock = network::protocol::SteadyClock());

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
