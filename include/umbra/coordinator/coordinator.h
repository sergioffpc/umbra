// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator of a distributed render: what orchestrates it, with no
// devices, no sync and no scene of its own. It reads the render settings
// without Hydra, hands out the sample passes of each product frame to the
// render nodes that ask, folds the partial films they send back into one
// film per product frame, denoises and writes the products. The render
// nodes open the stage themselves and render on their devices
// (include/umbra/remote/render_node.h); the messages between them are in
// include/umbra/remote/protocol.h.
//
// Joining. Any number of render nodes take part in a run, and each may
// join at any time: the coordinator listens for them throughout. As one
// connects, it is sent the run (kRun), with the frame in progress, and
// opens the stage itself, which may take minutes, while the others render
// on. It then joins (kJoin) with the identity of the stage it opened: the
// digest of each layer it used, and of its color configuration
// (include/umbra/render/stage_identity.h). The coordinator computed its own
// as it opened the stage, and accepts the render node (kAccepted) only when
// the two are the same; otherwise the render node would render another
// scene, and a film of its passes folded with the others' would be an
// image of neither. So it refuses it (kRefused), saying what differs, warns
// naming the render node and the difference, and closes its connection. A
// render node that cannot open the stage leaves (kLeave), saying why,
// which the coordinator warns of as of a refusal. One of another build is
// refused before, by the greetings
// (include/umbra/cluster/transport.h). An accepted render node is
// announced the current frame (kFrame), which it syncs straight from the
// load, commits, and asks for passes of, as every other render node does.
// A render node is named in the coordinator's lines by the number its
// welcome gave it, and its host once it has joined: "render node 2
// (render-02)".
//
// Handing out passes. Each product frame keeps a ledger of where each of
// its passes is (include/umbra/coordinator/pass_ledger.h): not yet handed
// out, held by a render node, returned, or folded. A render node asks for
// passes while it holds fewer than its devices that fit the frame
// (kCommitted); the coordinator answers whichever render node asks, in the
// order the requests come, with a block of the oldest product of the
// current frame that has passes to hand out: a range of consecutive
// passes, returned ones first, those the render node renders in T at its
// rate on that product, at least one, at most those left. No pass is kept
// for a render node, slow or fast: which ones are slow is for the figures
// to show. A product whose passes are all handed out holds up no request:
// its render node's devices move on to the next product while its last
// films come, and go back to it if passes of it return. When the frame has
// no pass left to hand out, the request waits: a render node holding
// passes may be lost, and its passes then answer it, or the next frame's
// announcement does. Once every pass of a product is folded, none can come
// back, and an empty block of it goes to every render node, which ends
// that product alone there; a render node that joins after it is told as
// it first asks. A render node's device that
// waits for passes sends what it rendered at once
// (include/umbra/remote/render_node.h), so that a product's end waits for
// its last batches only.
//
// The size of a block. Each render node has its own film interval T,
// which the coordinator chooses from what its films cost it, the shortest
// that keeps every render node's films within a share of its time, from
// 1 s to 60 s (include/umbra/coordinator/film_interval.h), and sends with
// each block. The coordinator measures a rate per render node
// and product, in passes per second, from the partial films the render
// node sends, one every T or so (include/umbra/remote/render_node.h): the
// passes of each film over the time since the last film of the product
// frame from the render node, or since its first block of it. A block of
// b = r·T passes keeps a render node of rate r busy about T, so a slow
// render node takes few passes, and when the passes run out, no render
// node holds more than about T of work: the tail of a frame stays bounded
// by about T, plus the error of the rate on the last block. A product
// frame starts from the rate of the same product at the frame before,
// since frames of one shot render at much the same rate; a render node
// that has not sent a film of the product yet has no rate, and gets a
// first block of one pass per device that fit the frame, as its kCommitted
// says, which every such device starts on at once.
//
// Folding films. A partial film holds, per pixel, its count of samples and,
// per var, the running mean of the passes of its ranges, and a pass
// computes the same on any device, so folding the films into the product
// frame's film as they arrive, each pixel weighted by its counts, gives
// the mean of every pass rendered, the image
// one render node rendering every pass gives, up to the rounding of the
// merge, in any order. Each
// product holds two films for the run, reserved at its start for the
// product's largest frame, into which the partial films fold chunk by
// chunk, and a render node sends a film only once the coordinator lets it,
// one at a time per product (include/umbra/coordinator/film_fold.h). A
// product frame is done once its film holds every pass; a film that would
// fold a pass a second time fails the run. Its file records how its camera
// saw the frame, worldToCamera and worldToNDC, as the first render node to
// commit the frame gave them (kCommitted): the coordinator, which holds no
// scene, evaluates no camera.
//
// Frames one after another. Once every product of frame N is done, frame
// N+1 is announced (kFrame), with its products' paths, and N is denoised
// and written from its films on a thread of its own while N+1 renders:
// each product's current film holds N's final film until its write ends,
// and until then no film of N+1 of that product is let go (kFilmSend), so
// that its folds wait; then both films become N+1's. The wait is rare: a
// render node sends its first film of N+1 only once it has rendered some
// of it (docs/adr/0036-frames-render-one-after-another.md).
//
//   folds    N ──────────┐ N+1 ─────────────┐ N+2 …
//   write                └ denoise, write N ┘ └ denoise, write N+1
//
// Display and progress. Both follow the render from the coordinator's side
// alone. The display shows the coordinator's own film of one product frame
// at a time, the oldest of the frame not yet whole, in the products'
// order: it begins as the product frame's turn comes, is updated each time
// a film of it folds, read between two folds, and ends once it holds every
// pass; it asks nothing of a render node. Each product frame's "Rendering
// <file>" line counts the passes folded plus those the render nodes'
// heartbeats say they finished that no folded film holds yet
// (include/umbra/coordinator/product_progress.h), so that it moves every
// second between two films; the lines show in the same order as the
// display.
//
// Figures. A render node sends its figures of a frame once the frame is
// over for it, as the next is announced or the run ends
// (include/umbra/remote/render_node_figures.h); the coordinator keeps
// them, and once the frame's products are written and every render node
// that rendered it has sent them, or is gone, it reports the frame: its
// summary line at info, its hints, and the report the request's
// `frame_ended` writes as the frame's `stats.<frame>.json`
// (include/umbra/coordinator/frame_report.h). After kEnd it waits for the
// last frame's figures, at most kSilence of its clock, before it closes
// the connections.
//
// Losses and leaving. A render node is lost when its connection closes or
// fails, when it is silent for kSilence (include/umbra/remote/liveness.h),
// the coordinator sending each a heartbeat every second from a thread of
// its own, whatever the rest of it is doing, when a send to it makes no
// progress for kSilence, and when a message of it does not decode or a film
// of it does not fit its product, of which it warns: a malformed message
// costs its sender, not the run. Its films are not watched: a render node
// heard is alive, a device that fails makes it leave, and one slow to
// render, a first pass longer than any bound included, is waited for. Its
// connection is closed, and every
// pass it held returns, to be handed out again first; a film of it
// arriving is discarded, intact the product's film, and its finished,
// unsent passes leave the progress. A render node that leaves (kLeave),
// asked to stop or its device failed, sends its films first, and only what
// no film holds returns; the run goes on, warning of a failure. Without a
// render node left, a run of a cluster waits for another to join, and a run
// without one fails. The coordinator waits for the first render node as
// long as it takes.
//
// Checkpoints, suspend, cancel and resume. The coordinator writes its run's
// checkpoint (include/umbra/render/checkpoint.h) from what it holds, each
// product's current film with the passes folded into it, read between two
// folds: it asks no render node for a copy, and sends none a message for
// it. Since frames render one after another, the checkpoint holds one
// frame, the current one: a periodic checkpoint due while the frame
// before is written waits for its write to end, so that every frame is
// either in its files or in the checkpoint. A suspend (RunControl) hands
// out no more blocks and asks every render node to stop (kStop): each
// sends its films and leaves (kLeave), and once every film is folded, or
// its render node lost, the coordinator writes the checkpoint and the run
// ends, suspended, saying that the same command resumes it. A first
// interrupt only asks for a second, which confirms the cancel
// (include/umbra/coordinator/cancel_confirmation.h); the cancel ends the
// run (kEnd) at once and deletes the checkpoint; so does a run that
// completes. A run without a cluster that loses its last render node
// writes the checkpoint before it fails, so that it resumes. A resumed run
// starts at the checkpoint's frame, each product frame from the checkpoint's
// film, its ledger handing out only the passes the film lacks: the render nodes
// that render them, their number and the cluster may be other than the first
// run's, since a pass computes the same on any of them.
//
//   render ──suspend──► kStop to all ─► films fold, all leave ─► checkpoint
//      │
//      ├──cancel──► kEnd, close ─► checkpoint deleted
//      └──last render node lost, no cluster──► checkpoint ─► error

#ifndef UMBRA_COORDINATOR_COORDINATOR_H_
#define UMBRA_COORDINATOR_COORDINATOR_H_

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "umbra/cluster/transport.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/display.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// Called on the thread that writes a frame, with the frame's number in the
// run, before it denoises and writes its products; it may wait, which
// holds the write, and the films of its products, so long.
using FrameWriting = std::function<void(std::uint32_t frame)>;

// Called on the coordinator's thread with the report of each frame, once
// the frame is over, every product of it in its file, in the order of the
// frames: what its `stats.<frame>.json` is written from. Never called for a
// frame that could not be written.
using FrameEnded = std::function<void(const FrameReport& report)>;

// Whether the render node a run without a cluster counts on, the one its
// command started, may still join it.
enum class Awaited : std::uint8_t {
  // It runs: it may be opening the stage, which takes what it takes.
  kMayJoin,
  // It has ended: no render node will join the run.
  kGone,
};

// Asked on the coordinator's thread, each round of a run without a cluster
// while no render node is in the run or joining it. A run whose answer is
// kGone fails, saying so, rather than wait for a render node that will
// never come.
using RenderNodeAwaited = std::function<Awaited()>;

// Whether render nodes may join a run from a cluster (--cluster).
enum class Cluster : std::uint8_t {
  // No: once the last render node is lost or leaves, the run fails.
  kNo,
  // Yes: once the last render node is lost or leaves, the run waits for
  // another to join.
  kYes,
};

// Whether a run starts anew or resumes from its checkpoint.
enum class RunStart : std::uint8_t {
  // Anew: a checkpoint written before is written over.
  kNew,
  // From the checkpoint, which its run directory holds.
  kResume,
};

// How often a run writes its checkpoint while it renders: a crash, an OOM
// kill or a power cut loses at most this much of the render. Fixed, so
// that every run has a checkpoint a user need not know of
// (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
inline constexpr std::chrono::minutes kCheckpointInterval{15};

// The checkpoints of a run (include/umbra/resume/checkpoint_file.h).
struct RunCheckpoints {
  // The checkpoint's file: `checkpoint` in the run directory.
  std::string path;
  // How often a checkpoint is written while the run renders, by the
  // coordinator's clock: kCheckpointInterval, which umbra never changes;
  // the tests shorten it.
  std::chrono::duration<double> interval = kCheckpointInterval;
  // umbra's version, and the commit it was built from, which the
  // checkpoint says of its run; the rest of the run's identity is the
  // coordinator's own.
  std::string version;
  std::string commit;
  // Whether the run resumes from the checkpoint at `path`.
  RunStart start = RunStart::kNew;
};

// What a run renders.
struct RunRequest {
  // The scene's file, which every render node opens by the same path.
  std::string scene;
  // The path of the RenderSettings prim to render with, or empty for the
  // stage's renderSettingsPrimPath.
  std::string settings;
  // The directory the products' relative files resolve against, or empty
  // for the current directory.
  std::string directory;
  // The time code of each frame, in the order they render; none for the
  // default time. At least one.
  std::vector<std::optional<double>> frames;
  // What shows the products while they render, if anything: see Display
  // and progress above.
  render::Display* UMBRA_NULLABLE display = nullptr;
  // Called as each frame's write starts, if set. umbra sets none: it is
  // the tests' seam, which hold a frame's write to see the next frame's
  // folds of its products wait for their films, a moment nothing else
  // outside the run can reach, since the write runs on a thread of its
  // own and takes what time it takes.
  FrameWriting writing;
  // Called with each frame's report, if set.
  FrameEnded frame_ended;
  // Whether render nodes may join from a cluster: see Cluster.
  Cluster cluster = Cluster::kNo;
  // Where and how often the run writes its checkpoint, and whether it
  // resumes from it; none writes none, which umbra never asks for: the
  // tests' runs that need no checkpoint.
  std::optional<RunCheckpoints> checkpoints = std::nullopt;
  // What asks the run to suspend or cancel, if anything; it outlives the
  // run, which requests the cancel in it once a second interrupt confirms
  // the first (include/umbra/coordinator/cancel_confirmation.h).
  render::RunControl* UMBRA_NULLABLE control = nullptr;
  // Whether the render node the run counts on without a cluster may still
  // join, if set: `umbra render` answers for the render node of its fork,
  // which may end before it joins. Unset, one may always join.
  RenderNodeAwaited awaited = nullptr;
};

// What the coordinator folded of one product frame.
struct ProductFrameFigures {
  // The product's file.
  std::string file;
  // The frame's number in the run, and the product's index in the
  // RenderSettings' order.
  std::uint32_t frame = 0;
  std::uint32_t product = 0;
  // The passes folded, each once: every pass of the product.
  device::PassRanges folded;
  // The passes the films folded held, summed: folded's count when no pass
  // was folded twice.
  std::uint64_t passes_folded = 0;
  // The partial films folded.
  std::uint64_t films = 0;
};

// A render node that took part in the run: what the coordinator kept of
// it over the run. Its figures of each frame are in each frame's report.
struct RenderNodeRun {
  // Its number in the run, from 1, which names it in the log.
  std::uint32_t number = 0;
  // Its host and devices, as it joined.
  std::string host;
  std::vector<remote::NodeDevice> devices;
  // How long it took to open the stage.
  std::chrono::nanoseconds load_time{};
  // Its commit of each frame, in their order: each device's fit and the
  // memory it held.
  std::vector<remote::CommittedFrame> commits;
  // Why it took no part in the rest of the run, when it was lost or left
  // before the run's end; empty when it stayed to the end.
  std::string gone;
};

// A render node that took no part in the run: refused, or unable to open
// the stage.
struct TurnedAway {
  // Its number in the run.
  std::uint32_t number = 0;
  // Its host, once it said it; empty when it left before joining.
  std::string host;
  // Why, as both ends warned of it.
  std::string reason;
};

// What a run did.
struct RunFigures {
  // Every product frame, frame after frame, each in the products' order.
  std::vector<ProductFrameFigures> products;
  // The render nodes that joined, in the order they did.
  std::vector<RenderNodeRun> render_nodes;
  // The report of every frame, in their order.
  std::vector<FrameReport> frames;
  // The render nodes refused, or that could not open the stage, in the
  // order they were.
  std::vector<TurnedAway> turned_away;
  // The bytes reserved for the two films of each product, by its index:
  // twice its largest frame's.
  std::vector<std::uint64_t> film_bytes;
  // How the run stopped before its last frame: kNone when it completed,
  // kSuspend when it was suspended, its checkpoint written, kCancel when it
  // was cancelled.
  render::RunStop stopped = render::RunStop::kNone;
  // The checkpoints written.
  render::CheckpointStatistics checkpoints;
};

// The identity of the stage of the file `scene`, opened as Coordinate opens
// it, which a render node's must match to take part in its run. Fails as
// opening the stage does, and when a layer cannot be read.
[[nodiscard]] std::expected<render::StageIdentity, core::Error> StageIdentityOf(
    const std::string& scene);

// Runs `request`'s render with the render nodes that connect to `listener`:
// opens the stage as a render node does and computes its identity, reads
// the settings at every frame and reserves the products' films, logging the
// memory at info; then, frame by frame, announces the frame, hands out its
// passes, folds the films, and denoises and writes its products while the
// next frame renders, as described above, calling the request's `writing`,
// if any, as each write starts, and accepting or refusing the render nodes
// as they join; ends the run (kEnd) once the last frame is written.
// With checkpoints, a resumed run starts at its checkpoint's frame, each of
// its products from the checkpoint's film, and one that does not resume
// writes its checkpoint every interval; a run asked to suspend writes it
// and ends, a run that completes or is cancelled deletes it, and a run
// that loses its last render node without a cluster writes it, and then
// fails, as Checkpoints, suspend, cancel and resume above says. A run
// whose frame cannot be denoised or written fails with that error as soon
// as the write fails, the frame after it given up, and writes the
// checkpoint of the frame that failed first, so that it resumes there. A
// frame whose render data fits no device of any render node in the run,
// every one of which committed it and sat it out, fails the run with
// kResourceExhausted naming the frame, rather than wait for passes no
// render node asks for; a render node still joining puts the failure off,
// since it may fit the frame.
// `clock` times the films' rates and costs, the render nodes' liveness and
// the checkpoints' interval. Logs at debug each render node's T as it
// changes, and at
// info as a render node joins or leaves and each product is written, and
// at warning as one is refused, cannot open the stage, is lost or leaves
// for a failure. Fails with the error of reading the stage or its
// settings, as ProductsOf (include/umbra/coordinator/products.h) fails,
// with kOutOfRange when the films cannot be reserved, with kUnavailable
// when the listener fails, the last render node is lost or leaves without
// a cluster, or the render node awaited without one is gone before it
// joined (RunRequest::awaited), with kFailedPrecondition, and
// that alone, when the checkpoint to resume from cannot be resumed ("the
// checkpoint cannot be resumed: <why>"): it cannot be read, is not of this
// run, or its products are not the scene's; and with the denoise's, a
// write's or the checkpoint's error.
[[nodiscard]] std::expected<RunFigures, core::Error> Coordinate(
    cluster::Listener& listener, const RunRequest& request,
    const remote::Clock& clock = remote::SteadyClock());

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_COORDINATOR_H_
