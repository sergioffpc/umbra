// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator's side of a distributed render: the workers of its
// cluster, which the render delegate drives as one device, the last of the
// render's (docs/adr/0022-remote-devices-are-reached-over-tcp.md,
// docs/adr/0024-workers-find-their-coordinator-by-mdns.md). This file owns
// the theory of a distributed render's run; the worker's side is in
// include/umbra/remote/worker.h, and the transport under both in
// include/umbra/cluster/transport.h.
//
// A distributed render has one coordinator, which runs Hydra, the render
// pass, the counters of sample passes and the render buffers, and workers,
// processes of umbra on other machines whose devices render for it. Each
// worker holds a replica of the render data in each of its devices, built
// from the change sets the coordinator sends it, so nothing crosses the
// network while a pass renders
// (docs/adr/0013-devices-render-from-their-own-memory.md). A run goes:
//
//   coordinator                              worker
//   accepts its two connections  ◄────────── connects, control then data
//                                ◄── join ── its host and its devices
//   for each frame, as soon as its change set is built:
//     change set (data)          ─────────►  kept until its devices move to
//                                             the frame, then committed
//                                ◄── committed ──
//   for each render product, once a worker has room for it:
//       product (control)        ─────────►  its devices start, taking
//                                ◄── block request ── batches from its
//       a block from the counter ── block ─►   blocks (include/umbra/
//       ... until it has no pass at hand,       remote/blocks.h)
//       then an empty block      ── block ─►  its devices finish; it
//                                             merges their films
//                                ◄── film (data) ── one film, one count
//       then the next product    ─────────►  as above
//     once every film of the product is in: merges them in the order of
//     session ids, then denoises
//   end of the run               ── end ───►  frees its render data
//
// and both ends send a heartbeat every second, from a thread of its own,
// on the control connection.
//
// Each worker moves through the products, and the frames, on its own, as
// each device of a render does (src/delegate/frame_render.h owns that
// theory). Workers is thus a device that renders several products at once
// (device::RemoteWorkers): each Render waits for the films of its own
// product while the workers that left it render the next.
//
// The frames are numbered by the commits. The change set of frame N+1 goes
// out as soon as it is built, while the workers render frame N, with its
// frame's number: a worker keeps it, and its devices commit it as they move
// to the first product of that frame, so they hold N's render data while
// they render N. The render may commit N+1 before it has room for the last
// products of N, so each product carries the number of the frame the render
// gave AwaitRoomFor for it. A worker sent no
// product yet while no product of an earlier frame is in progress, which
// renders nothing its commit could change, commits each change set at once
// instead, and renders from its frame on. A worker thus
// holds at most two frames of render data, the one it renders and the next,
// in the order the change sets were sent; the render delegate commits frame
// N+2 only once frame N is finished.
//
// A worker may leave the run at any time (include/umbra/remote/worker.h):
//
//                                ◄── film (data) ── the passes it rendered
//                                ◄── leave ── the passes it returns
//   returns the rest of its      ── end ───►  closes
//   blocks, as returned ranges
//
// The coordinator records the blocks it hands each worker of each product,
// in the order it sends them, which is the order the worker takes them in,
// so the passes the worker took are the first of them. On its leave it
// returns the rest of its blocks of the product it rendered last, from its
// own record rather than the worker's list, since a block may have been on
// its way when the worker left, as returned ranges, which it keeps beside
// the product's counter (include/umbra/remote/returned_passes.h); the films
// of the products before, sent before the leave, hold every pass of their
// blocks. The passes of a block stay held until a film that holds them is
// taken in, or they are returned. A request no pass is at hand for waits
// until a range is returned or every pass held is reported taken
// (include/umbra/remote/blocks.h), unless a later product the worker may
// render has a pass at hand; then an empty block ends the product for the
// worker. A worker that left renders nothing
// more of the run.
//
// The passes a worker returns need a device that holds their frame. With
// devices of its own, the coordinator's devices come back for them, woken
// by the bell it rings as they come back (return_bell), rebuilt to the
// product's frame when they hold a later one, from the snapshot of the
// copy of the stage (RebuildTo, MoveForward; see
// src/delegate/frame_render.h); Render waits for its product's films until
// none of the passes returned is left for them. With no device of its own, the
// coordinator sends a worker that finds nothing left of its product back to an
// earlier product with passes returned that no other worker is on or may move
// to (docs/adr/0027-devices-run-one-frame-ahead.md): of a frame its devices
// hold, or of the oldest frame in progress, whose snapshot the coordinator
// keeps until it is merged. To that frame, the coordinator rebuilds the
// worker's render data first: the snapshot, with every id its devices hold
// removed, to commit at once, then the change sets after it again, which its
// devices commit as they move forward. The worker renders the returned passes
// as a stint, a product of a number of its own that shares the earlier
// product's counter, and its films of the product are combined into one before
// the merge. Passes returned once no worker may render them are lost, with a
// warning, and the product has fewer samples than it asks for.
//
// The coordinator renders as it would alone, its own devices taking
// batches from each product's counter, and Workers, a device of its render,
// taking blocks from the same counter for its workers, so every pass goes
// to exactly one device of one machine. Each Render waits for the films of
// every worker of its product, then merges them in the order of their
// session ids into one film, its own, which the render pass merges after
// its other devices': the coordinator's devices are session 0 and come
// first, then the workers from 1 up (see include/umbra/remote/films.h). The
// denoiser then runs once, on the coordinator, on the merged render buffers.
//
// A worker is one of the run once its join has arrived. The workers joined,
// and still connected, at the run's first commit, which waits for the joins
// on their way, render from it. A coordinator with no device of its own
// waits, at its first commit, for a worker to join.
//
// A worker may join at any time after, while the run renders. It has
// missed the change sets before it, so it first receives a snapshot of the
// stage (src/remote/stage_copy.h), which its devices commit at once, then
// the change set of every later commit, in order, on the same data
// connection. The copy of the stage trails the commits: it holds the frame
// of the oldest product in progress, so that a worker joining while frames
// overlap may render that frame too; the change sets of later frames, kept
// as sent, follow the snapshot, each committed as the worker's devices
// move to its frame:
//
//   coordinator                              worker
//   ... the run renders              ◄── join ── its host and its devices
//     snapshot of frame N (data)     ─────────►  its devices commit it
//     change set of N+1 (data)       ─────────►  kept until they move to N+1
//                                    ◄── committed ── for the snapshot
//   once it has committed the snapshot, and every change set of a commit
//   since, the first open product of frame N, or a later one, with a pass
//   at hand:
//     product (control)              ─────────►  as any worker
//
// Its blocks come from the product's counter, returned ranges first, as
// every other worker's, so a worker that joins late changes which machine
// renders a pass, not whether the pass is merged once. Its film merges in
// the order of its session id, after those of the workers before it. Its
// failure to commit the snapshot does not stop the render: it renders
// nothing of the run, with a warning.
//
// A run that suspends or is cancelled
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) stops the counter
// of every product in progress (device::PassCounter::Stop), which then counts
// as spent: every worker's next request gets an empty block, so each
// finishes the blocks it holds, at most about two of kBlockTime
// (include/umbra/remote/blocks.h), and sends its film and its count as at
// the end of a product. The coordinator merges them, with the ranges of the
// passes they hold, into its own film of each product, which a checkpoint
// keeps; then the run ends, and each worker goes back to looking for a
// coordinator.
//
// A periodic checkpoint is taken while the products render: it raises a
// copy request of each product rendering, and waits for every device's
// copy of its film (include/umbra/device/host_film.h). Workers answers it
// as any device does, for its workers:
//
//   coordinator                              worker
//   a checkpoint's copy request
//     film request (control)     ─────────►  between two batches, its
//                                             devices copy their films,
//                                             for a second at most
//                                ◄── film copy (data) ── their merge, with
//                                             the ranges of passes it holds
//   once every worker asked has answered, sent its film or is lost: the
//   merge of their films, each one's last copy or its film, into its own,
//   with their ranges
//
// Each worker on the product is asked, under the product's number or its
// stint's. A copy holds the passes its devices' copies hold, which are not
// the first passes of its blocks, so it carries their ranges; it is no film
// of the product: it holds no pass back from the others, and the product's
// end merges the films alone. Only a worker handed blocks of the product
// is asked; one that has finished it lets its film answer. A device that
// does not copy within a second, waiting for a block in the product's tail
// or rendering a long batch, answers with its last copy: fewer of its
// passes, never one twice. The merge of the copies holds every pass once:
// the passes a worker holds are its own until a leave or a loss returns
// them, a worker that leaves has sent its film first, and a copy of a
// worker lost is dropped; the answer is written under the lock, and a loss
// after it empties the film before the passes go back to the others. A
// worker whose data connection carries nothing for kSilence after the
// request is lost (include/umbra/remote/liveness.h), and the copy is
// written without it. Only a checkpoint's request is answered: a
// display's, every few hundred milliseconds, would have every worker send
// its whole film as often, so a display shows the workers' films once each
// product ends, or as a checkpoint's copy holds them.
//
// A worker that renders, and reports a failed commit or render, fails the
// render with an error that names it.
//
// A worker may also fail without a word: fall silent, or lose a
// connection (include/umbra/remote/liveness.h). The coordinator holds it
// failed, lost, once it has heard nothing from it for kSilence, from its
// join on, or once either of its connections fails or closes before it
// leaves, and the render goes on without it. What goes out on a worker's
// data connection goes from a queue of its own, on a thread of its own, so
// that one that stops reading holds up only itself, and only for a while:
// once no byte of a send to it has left for kSilence, it is held failed as
// a silent one is (liveness.h), its queue dropped, and no later commit
// queues for it:
//
//   ... the products render          ── silence, a send stalled, or a
//                                       connection closed
//   closes its connections; drops what still arrives, its films included
//   gives back, as a leave's, in each product in progress, every pass of
//   its blocks not in a film already taken in, which is still held
//
// Those passes go to the others still on that product, workers and the
// coordinator's devices alike, so each pass of the product still reaches
// the merge once (include/umbra/remote/returned_passes.h). A worker lost
// renders nothing more of the run; should it come back, it joins as a new
// worker, with a new session id, and catches up from a snapshot.

#ifndef UMBRA_REMOTE_WORKERS_H_
#define UMBRA_REMOTE_WORKERS_H_

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/bell.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/remote_workers.h"
#include "umbra/device/worker_figures.h"
#include "umbra/remote/films.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/returned_passes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

namespace internal {
// The answer of a worker to a commit, its request for a block, its leave,
// its film, and the header of a change set, laid out in
// src/remote/messages.h.
struct CommittedMessage;
struct BlockRequest;
struct LeaveMessage;
struct FilmMessage;
struct FilmCopyMessage;
struct ChangeSetHeader;
// When a worker's devices commit a change set, in src/remote/messages.h.
enum class CommitWhen : std::uint8_t;
// The copy of the stage that snapshots are written from, in
// src/remote/stage_copy.h.
class StageCopy;
}  // namespace internal

// Whether a coordinator renders on devices of its own besides its workers.
enum class OwnDevices : std::uint8_t {
  // It has devices of its own, which render from the first frame on.
  kSome,
  // It has none (--devices=none): its first commit waits for a worker.
  kNone,
};

// The workers of a coordinator's cluster, as one device of its render. It
// accepts the workers that connect, from a thread of its own, and sends
// each a heartbeat every second, from another. Its name is "workers"; the
// frame's figures never list it by that name, since it is no device of the
// coordinator's: its figures are its workers', which they list apart. It
// keeps the returned passes of each product it renders, which the
// coordinator's devices take from once the product's counter has no new
// pass, and which wake its waits.
class Workers final : public device::Device, public device::RemoteWorkers {
 public:
  // Accepts the workers that connect through `listener`, which outlives
  // it, for a coordinator with `own` devices, timing their silence by
  // `clock` (include/umbra/remote/liveness.h).
  static std::unique_ptr<Workers> Start(cluster::Listener& listener,
                                        OwnDevices own,
                                        Clock clock = SteadyClock());

  // Takes `listener`, `own` and `clock`; Start is the way to build one, and
  // this is public only for std::make_unique.
  Workers(cluster::Listener& listener UMBRA_LIFETIME_CAPTURE_BY_THIS,
          OwnDevices own, Clock clock);
  // Ends the run: stops accepting, tells every worker the run is over,
  // waits a little for each to close its connections, then closes them.
  ~Workers() override;
  Workers(const Workers&) = delete;
  Workers& operator=(const Workers&) = delete;
  Workers(Workers&&) = delete;
  Workers& operator=(Workers&&) = delete;

  // "workers".
  [[nodiscard]] std::string_view name() const override { return "workers"; }

  // Applies `changes` to the copy of the stage, as the next frame, and
  // sends it to every worker that renders this run, at the run's first
  // commit every worker connected so far, and to every worker catching up,
  // each to commit as its devices move to the frame, or at once for one
  // sent no product yet. Waits until it has gone out to each worker that
  // renders, or that worker is lost, but for no answer, and not for a
  // worker catching up. Without devices of its own, the first commit first
  // waits for a worker, saying so on stderr. A halt (Halt) ends both
  // waits. A worker the change set cannot be sent to, or to which no byte
  // of it goes out for kSilence (liveness.h), is lost, with a warning, and
  // the commit's figures leave it out. Fails with the first
  // failure, in the order of session ids, that a worker which renders has
  // reported and no render has yet.
  [[nodiscard]] std::expected<void, core::Error> Commit(
      const device::ChangeSet& changes) override;

  // False: the figures it gives are its workers', one per worker
  // (last_commit_workers), which a frame lists apart; see the class.
  [[nodiscard]] bool HasOwnFigures() const override { return false; }

  // True: Render answers a checkpoint's copy request
  // (device::CopyRequest::checkpoint_generation) with the merge of its
  // workers' films so far, which it asks them for; a display's request it
  // leaves unanswered, since each answer crosses the network.
  [[nodiscard]] bool CanCopyOnRequest() const override { return true; }

  // Itself: see the class.
  [[nodiscard]] device::RemoteWorkers* remote_workers() override {
    return this;
  }

  // Waits until a worker that renders has no pass at hand in the products
  // it renders, or none is in progress, or none renders, or every pass of
  // every product in progress is reported taken, stopped ones included, or
  // the render is halted; then reserves for the product of `passes` the
  // next number, and `frame`, which it has committed, and may have
  // committed the frame after.
  void AwaitRoomFor(const device::PassCounter& passes,
                    std::uint32_t frame) override UMBRA_EXCLUDES(mutex_);

  // Opens the product, of `frame`, rendered from `passes`, as reserved by
  // AwaitRoomFor, or else as the next product of the last commit's frame,
  // and has every worker that may render it and has no product move to it.
  // Workers take blocks of `passes` until none is left, then merges their
  // films in the order of their session ids into `film`, once, after the
  // last. While it waits, it answers each copy request a checkpoint raises
  // through `frame` (device::CopyRequest::checkpoint_generation): it asks
  // every worker that renders the product for its film so far, and once
  // each has answered, sent its film, or is lost, writes into `film` the
  // merge of those films, with the ranges of passes they hold, stamped
  // with the request; a worker that sends nothing towards its answer for
  // kSilence is lost (liveness.h). A worker that leaves returns the passes
  // it did not render, which the others, and the coordinator's devices
  // once `passes` has no new pass, take; a worker that fails (liveness.h) gives
  // back every pass of its blocks, its film dropped. It returns once every
  // worker the product went to has sent its film and no pass is left, returned
  // or held, or once no worker can take part in the product any more. A product
  // no worker rendered a pass of leaves `film` with none. `batches` stays
  // empty: the batches are the workers'. Fails with the first failure a
  // worker of the product reported, naming it.
  [[nodiscard]] std::expected<void, core::Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override
      UMBRA_EXCLUDES(mutex_);

  // See last_commit_workers_.
  [[nodiscard]] std::vector<device::WorkerFigures> last_commit_workers()
      const override {
    return last_commit_workers_;
  }
  // See render_workers_.
  [[nodiscard]] std::vector<device::WorkerFigures> TakeRenderWorkers(
      const device::PassCounter& passes) override UMBRA_EXCLUDES(mutex_);

  // Whether the returned passes of the product of `passes` hold a range,
  // the counter not stopped.
  [[nodiscard]] bool HasReturnedPasses(
      const device::PassCounter& passes) override UMBRA_EXCLUDES(mutex_);
  // See return_bell_.
  [[nodiscard]] core::Bell& return_bell() override { return return_bell_; }

  // Rebuilds `device`, which holds frame `held`, to the frame of the open
  // product of `passes`, as a worker's devices are rebuilt: the snapshot of
  // the copy of the stage, with every id the device holds removed, which it
  // finds by applying the change sets kept up to `held` to the copy's ids.
  // First waits until it has committed frame `held` itself, on the thread
  // the render commits it on, or the counter is stopped; the copy of the
  // stage then stays at the product's frame until MoveForward. Fails with
  // kUnavailable when the counter is stopped first, no product of it is
  // open, or the copy of the stage holds another frame; with the error of
  // a change set kept that does not read; and with the device's.
  [[nodiscard]] std::expected<void, core::Error> RebuildTo(
      const device::PassCounter& passes, device::Device& device,
      std::uint32_t held) override UMBRA_EXCLUDES(mutex_, stage_mutex_);

  // Commits to `device`, rebuilt by RebuildTo, the change sets kept after
  // the frame it was rebuilt to, up to frame `held`, and lets the copy of
  // the stage move on. Fails with kInternal for a device not rebuilt, with
  // the error of a change set kept that does not read, and with the
  // device's.
  [[nodiscard]] std::expected<void, core::Error> MoveForward(
      device::Device& device, std::uint32_t held) override
      UMBRA_EXCLUDES(mutex_, stage_mutex_);

  // Ends the waits of a commit, for a worker to join and for its change set
  // to go out, and of AwaitRoomFor, for the rest of the run: a commit then
  // returns with the workers it has, and a worker's change set that has not
  // gone out yet goes out after it, or not at all. The film of a product a
  // worker renders is still waited for, so that the passes it rendered
  // reach the merge, and the checkpoint of a run suspended.
  void Halt() override UMBRA_EXCLUDES(mutex_);

 private:
  // A message to send a worker, written; defined in src/remote/workers.cc.
  struct Outgoing;
  // A change set queued for a worker's data connection, defined there too.
  struct QueuedChangeSet;
  // One worker, as it joined, defined there too.
  struct Member;
  // A film a worker sent, defined there too.
  struct Film;
  // A copy of a worker's film, sent for a checkpoint, defined there too.
  struct Copy;
  // A worker's part in one product, defined there too.
  struct Part;
  // What changes of a worker during the run, defined there too.
  struct MemberState;
  // A product being rendered, while its Render runs, defined there too.
  struct Product;
  // A rebuild of a member's render data to an earlier frame, defined there
  // too.
  struct Rebuild;

  // Bytes written once and shared by whatever sends or keeps them: a
  // change set's payload, a snapshot's, a rebuild's; never null.
  using SharedBytes = std::shared_ptr<const std::vector<std::byte>>;

  // Whether the run's first commit has gone out.
  enum class Run : std::uint8_t {
    // No commit yet: every worker that connects will render.
    kBeforeFirstCommit,
    // The first commit has gone out: a worker that connects now catches up
    // from a snapshot.
    kCommitted,
    // The run is over: a worker's connections closing is its goodbye, no
    // failure.
    kEnded,
  };

  // Whether the render the workers take part in is halted, for good.
  enum class Course : std::uint8_t {
    // Commits wait for a worker and for their sends, and AwaitRoomFor for
    // room.
    kRendering,
    // Halted (Halt): none of those waits.
    kHalted,
  };

  // The number and frame AwaitRoomFor reserved for a product.
  struct Reservation {
    // Its number in the run.
    std::uint32_t number = 0;
    // The number of its frame.
    std::uint32_t frame = 0;
  };

  // Whether a member a change set goes to renders the run.
  enum class Renders : std::uint8_t { kYes, kNo };

  // A member a change set goes to, defined in src/remote/workers.cc.
  struct Receiver;

  // A film a Render took in.
  struct TakenFilm {
    // The member that sent it; never null.
    Member* member = nullptr;
    // The number it rendered the product under: the product's, or that of
    // a stint of it (Product::stint_of).
    std::uint32_t number = 0;
    // The film; null when the member was lost before it was taken in, or
    // left with none.
    const Film* UMBRA_NULLABLE film = nullptr;
  };

  // Render's answers to the checkpoints' copy requests of its product.
  struct CopyRound {
    // The request the workers were last asked for their films by, whose
    // answer is still to be written; 0 while none is.
    std::uint64_t asked = 0;
    // The last request Render's film answers.
    std::uint64_t answered = 0;
    // Whether Render's film holds a copy, which the product's end replaces.
    enum class Written : std::uint8_t { kNo, kYes };
    // See Written.
    Written written = Written::kNo;
  };

  // The films a copy request is answered with, gathered under the lock and
  // merged outside it.
  struct GatheredCopy {
    // The films, in the order of session ids, a member's stints after its
    // first render of the product: its film taken in, or its last copy.
    std::vector<SessionFilm> films;
    // The passes they hold.
    device::PassRanges ranges;
    // The session ids of the members whose copies, not films, it holds.
    std::set<std::uint32_t> copied;
  };

  // What one of Render's waits for its product ends with.
  struct FilmsWait {
    // What Render does next.
    enum class Next : std::uint8_t {
      // Merges `films`: the product is settled.
      kSettled,
      // Sends the requests for films recorded in the outboxes.
      kAsk,
      // Holds `silent` lost.
      kLose,
    };

    // See Next.
    Next next = Next::kSettled;
    // The product's films, in the order of session ids.
    std::vector<TakenFilm> films;
    // The members that sent nothing towards their answer for kSilence.
    std::vector<const Member*> silent;
  };

  // The films a Render took in, gathered for the merge.
  struct GatheredFilms {
    // The films that hold passes, one per member, viewing what the members
    // sent, or `combined`.
    std::vector<SessionFilm> films;
    // The means of the films of a member that rendered the product in more
    // than one stint, combined into one, which `films` views.
    std::vector<std::vector<float>> combined;
    // The passes they hold.
    device::PassRanges ranges;
    // How many those are.
    std::uint64_t passes = 0;
  };

  // Whether a member catching up has caught up.
  enum class CaughtUp : std::uint8_t {
    // It has not: it is not catching up, or has a change set to answer.
    kNo,
    // It has: it renders from now on.
    kYes,
    // It failed a change set, or its answer was unreadable: it renders
    // nothing of the run.
    kFailed,
  };

  // Accepts workers until `stop`, each as a Member that joins, with a
  // thread of its own that runs Serve and another that runs ReadFilms.
  void Accept(const std::stop_token& stop) UMBRA_EXCLUDES(mutex_);
  // Admits `member` once its join has arrived, then reads its control
  // connection; refuses it, with a warning, when no join arrives within
  // kJoinWait, or before `stop`.
  void Serve(Member& member, const std::stop_token& stop)
      UMBRA_EXCLUDES(mutex_);
  // Moves `member`, whose join has arrived, from joining_ to members_, and
  // says so on stderr: as a worker that renders the run when the run's
  // first commit is still to come, and otherwise as one that catches up,
  // sending it the snapshot.
  void Admit(Member& member) UMBRA_EXCLUDES(mutex_, stage_mutex_);
  // Admits `member` once the run's first commit has gone out: queues it the
  // snapshot of the stage, under stage_mutex_, so that the change sets of
  // later commits follow it. Waits for no send.
  void AdmitLate(Member& member) UMBRA_EXCLUDES(mutex_, stage_mutex_);
  // Commits to `device`, a device of the coordinator's that holds frame
  // `held`, the rebuild of its render data to frame `frame`, which the copy
  // of the stage must hold: RebuildTo once it has found the frame.
  [[nodiscard]] std::expected<void, core::Error> CommitRebuild(
      device::Device& device, std::uint32_t frame, std::uint32_t held)
      UMBRA_EXCLUDES(mutex_, stage_mutex_);
  // Commits to `device` the change sets kept of the frames after `from`, up
  // to `held`, in order: MoveForward, the copy of the stage held at `from`.
  // Reads them under stage_mutex_, and the device commits them outside it.
  [[nodiscard]] std::expected<void, core::Error> CommitKept(
      device::Device& device, std::uint32_t from, std::uint32_t held)
      UMBRA_EXCLUDES(mutex_, stage_mutex_);
  // Queues for `member`, admitted late, the snapshot of the stage, of
  // frame `frame`, and the change sets kept after it, each behind its
  // header.
  void QueueSnapshot(Member& member, std::uint32_t frame)
      UMBRA_REQUIRES(stage_mutex_);
  // Applies to the copy of the stage the change sets kept, up to the frame
  // of the oldest product in progress.
  void AdvanceStage() UMBRA_REQUIRES(stage_mutex_) UMBRA_EXCLUDES(mutex_);
  // The frame of the oldest product open or reserved, or yet to be
  // reserved (opening_frame_), or that a device of the coordinator's was
  // rebuilt to (rewound_); the last frame committed when none is.
  [[nodiscard]] std::uint32_t OldestFrameInProgress() const
      UMBRA_REQUIRES(mutex_);
  // The control connections of the members still connected.
  [[nodiscard]] std::vector<cluster::Connection*> OpenControls() const
      UMBRA_EXCLUDES(mutex_);
  // Reads `member`'s control connection until it closes, or the member is
  // silent for kSilence, as `silence`, started at its join, times it: its
  // commits, its requests for blocks, its failures and its heartbeats; or
  // until something is to go out on its data connection and no byte of it
  // has for kSilence (ProgressWatch). Each end loses the member (Lose).
  void Read(Member& member, SilenceWatch& silence) UMBRA_EXCLUDES(mutex_);
  // Ends the reading of `member`, whose control connection `received`
  // found closed or failed: loses it, unless it left, and marks its link
  // closed.
  void EndReading(const Member& member,
                  const std::expected<cluster::Received, core::Error>& received)
      UMBRA_EXCLUDES(mutex_);
  // Reads `member`'s data connection until it closes, or `stop`: keeps each
  // film in its state (KeepFilm); fails the member on anything else.
  void ReadFilms(Member& member, const std::stop_token& stop)
      UMBRA_EXCLUDES(mutex_);
  // Keeps `film`, of `member`, until its product's Render takes it in:
  // dropped when the member is lost or the product closed.
  void KeepFilm(const Member& member, const internal::FilmMessage& film)
      UMBRA_EXCLUDES(mutex_);
  // Reads the copy of its film `member` sent, `payload`, and keeps it
  // (KeepCopy); a copy it cannot read fails the member.
  void ReadCopy(const Member& member, std::span<const std::byte> payload)
      UMBRA_EXCLUDES(mutex_);
  // Keeps `copy`, of `member`, as its last copy of the film of its product,
  // until its Render answers a copy request with it: dropped when the
  // member is lost, the product closed, or its film is in. Fails the
  // member when the copy is not laid out as the product's film, or holds a
  // pass not handed to it.
  void KeepCopy(const Member& member, const internal::FilmCopyMessage& copy)
      UMBRA_EXCLUDES(mutex_);
  // Why `copy`, of a product laid out as `layout`, cannot be the copy of
  // `part`'s member; none when it can.
  [[nodiscard]] static std::optional<std::string> CheckCopy(
      const Copy& copy, const device::FilmLayout& layout, const Part& part);
  // Ends the reading of `member`'s data connection, closed: loses it unless
  // it left, and marks it closed, so that no film of it is waited for.
  void EndOfData(const Member& member) UMBRA_EXCLUDES(mutex_);

  // Holds `member` failed, as `why` says, unless it left or reported a
  // failure already: it renders nothing more of the run, every pass of its
  // blocks of each product in progress goes back, but those its films taken
  // in hold, and its connections are closed, so that nothing more of it is
  // read. Reassigns the others, and warns.
  void Lose(const Member& member, std::string_view why) UMBRA_EXCLUDES(mutex_);
  // Gives back the passes of `state`'s parts, a lost `member`'s, in each
  // product open, as ReturnLost of one part; gives how many.
  [[nodiscard]] std::uint64_t ReturnLost(const Member& member,
                                         MemberState& state)
      UMBRA_REQUIRES(mutex_);
  // Gives back to `returns` the passes of the blocks recorded in `part`, a
  // lost member's or one with no film of it to come, but the first
  // `filmed`, all still held, as a leave's, those it reported taken taken
  // off the progress first; gives how many. The record keeps those its
  // film holds.
  [[nodiscard]] static std::uint64_t ReturnLost(Part& part,
                                                ReturnedPasses& returns);
  // Warns that `member` was lost, as `why` says, its `returned` passes
  // going to the others.
  static void WarnLost(const Member& member, std::string_view why,
                       std::uint64_t returned);
  // Handles one message of `member`'s control connection.
  void Handle(Member& member, const cluster::Received& received)
      UMBRA_EXCLUDES(mutex_);
  // Answers `member`'s request for a block, `payload`, from its product's
  // counter, or keeps it until it can be answered; reassigns.
  void AnswerRequest(const Member& member, std::span<const std::byte> payload)
      UMBRA_EXCLUDES(mutex_);
  // Takes `member`'s leave, `payload`: returns the rest of its blocks of
  // the product it rendered last to its counter, reassigns the others,
  // waits for the films it sent before the leave, then answers the leave.
  void Leave(Member& member, std::span<const std::byte> payload)
      UMBRA_EXCLUDES(mutex_);
  // Records `leave` of `member`, and gives the passes it returned.
  [[nodiscard]] std::uint64_t RecordLeave(const Member& member,
                                          const internal::LeaveMessage& leave)
      UMBRA_REQUIRES(mutex_);
  // The numbers of the open products whose film `state`'s member sent, as
  // it asked blocks of them, and which are not in yet.
  [[nodiscard]] std::vector<std::uint32_t> FilmsDue(
      const MemberState& state) const UMBRA_REQUIRES(mutex_);
  // Waits until `member`'s films of the products `due` are in, or their
  // products have ended, or its data connection closed, or it failed or
  // was lost.
  void AwaitFilms(const Member& member, std::span<const std::uint32_t> due)
      UMBRA_EXCLUDES(mutex_);
  // Whether a product of `due` is still open with no film of `state`'s
  // member in.
  [[nodiscard]] bool IsAnyFilmDue(const MemberState& state,
                                  std::span<const std::uint32_t> due) const
      UMBRA_REQUIRES(mutex_);
  // Records that `member` failed, as `failure` says, and wakes the waits.
  void Fail(const Member& member, std::string failure) UMBRA_EXCLUDES(mutex_);
  // `member`'s state.
  [[nodiscard]] MemberState& StateOf(const Member& member)
      UMBRA_REQUIRES(mutex_);
  // The members that may still render, counted: connected, and neither
  // left nor failed.
  [[nodiscard]] std::size_t OpenMembers() const UMBRA_REQUIRES(mutex_);
  // Counts the change set of a commit, the next frame, as owed by every
  // member that renders, at the run's first commit after StartRun, and by
  // every member catching up still connected, and gives them, each with
  // the header of its change set.
  [[nodiscard]] std::vector<Receiver> OweChangeSet() UMBRA_EXCLUDES(mutex_);
  // When `state`'s member, owed the change set of frame `frame`, just
  // counted, commits it: at once when it renders nothing it could change
  // under, nor may be sent a product of an earlier frame.
  [[nodiscard]] internal::CommitWhen CommitWhenFor(const MemberState& state,
                                                   std::uint32_t frame) const
      UMBRA_REQUIRES(mutex_);
  // Queues the change set `payload` for each of `receivers`, behind its
  // header, recording its place in the member's queue; under stage_mutex_,
  // as Queue.
  static void QueueChangeSet(std::span<Receiver> receivers,
                             const SharedBytes& payload);
  // Waits until the change set queued for each of `receivers` that render
  // has gone out, or it can no longer go out, or the render is halted;
  // then keeps the figures of the sends done into last_commit_workers_, and
  // gives the first failure one of them reported. A member catching up is
  // not waited for.
  [[nodiscard]] std::expected<void, core::Error> RecordSent(
      std::span<const Receiver> receivers) UMBRA_EXCLUDES(mutex_);
  // Whether the change set queued for one of `receivers` is still to go
  // out, to a member that renders, is connected and reported no failure.
  [[nodiscard]] bool IsAnySending(std::span<const Receiver> receivers) const
      UMBRA_REQUIRES(mutex_);
  // Whether the change set queued for `receiver`, a member that renders, is
  // connected and reported no failure, is still to go out.
  [[nodiscard]] bool IsSending(const Receiver& receiver) const
      UMBRA_REQUIRES(mutex_);
  // RecordSent for `receiver`, one of them.
  [[nodiscard]] std::expected<void, core::Error> RecordSent(
      const Receiver& receiver) UMBRA_REQUIRES(mutex_);
  // Records `member`'s answer to a change set, `committed`, and wakes the
  // waits. A member catching up that has now committed every change set
  // sent to it renders from then on, and moves to a product.
  void RecordCommitted(
      Member& member,
      std::expected<internal::CommittedMessage, core::Error> committed)
      UMBRA_EXCLUDES(mutex_);
  // Makes `state`'s member one that renders when it was catching up and has
  // answered, well, every change set it was sent. Records a failure of the
  // member when its last answer is one.
  [[nodiscard]] static CaughtUp CatchUp(MemberState& state);
  // The block that answers `member`'s `request`, from its product's
  // counter, after counting the passes it has taken into the progress;
  // empty when it renders no open product of that number, or may move on.
  // None when the request is to wait, kept in its part.
  [[nodiscard]] std::optional<device::PassBatch> HandBlock(
      const Member& member, const internal::BlockRequest& request)
      UMBRA_REQUIRES(mutex_);
  // A block of `wanted` passes of `product` for `state`'s member, recorded
  // in its `part`: empty once every pass of the product is reported taken
  // (ReturnedPasses::IsAllReported), or it has no pass at hand and a later
  // product the member may render has one; none while it has no pass at
  // hand but may get one back from a leave.
  [[nodiscard]] std::optional<device::PassBatch> TakeFor(MemberState& state,
                                                         Part& part,
                                                         const Product& product,
                                                         std::uint32_t wanted)
      UMBRA_REQUIRES(mutex_);
  // Counts the passes of a product `state`'s member says it has taken,
  // `taken` in all, into `returns`, each once, as `part` records them,
  // still held until its film is taken in; records a failure of the member
  // when it says it took more than it was handed.
  static void CountTaken(MemberState& state, Part& part,
                         ReturnedPasses& returns, std::uint64_t taken);
  // The open product numbered `number`; null when there is none.
  [[nodiscard]] Product* UMBRA_NULLABLE Find(std::uint32_t number) const
      UMBRA_REQUIRES(mutex_);
  // The open product the render pass opened over the counter `passes`, not
  // a stint of it; null when there is none, as once its Render has ended.
  // `passes` is only compared, by its address.
  [[nodiscard]] const Product* UMBRA_NULLABLE
  FindOpened(const device::PassCounter& passes) const UMBRA_REQUIRES(mutex_);
  // Whether `state`'s member may move to `product`: open to members, after
  // the last product sent to it, of a frame it holds or the change set of
  // which it has.
  [[nodiscard]] static bool CanMoveTo(const MemberState& state,
                                      const Product& product);
  // Whether `state`'s member, which renders, may go back to `product`, a
  // product it cannot move to (CanMoveTo), with no device of the
  // coordinator's own: one it has passed, of its frame or the next, or one
  // of a frame before its own that the copy of the stage holds, so that it
  // can rebuild its render data to it.
  [[nodiscard]] bool CanGoBackTo(const MemberState& state,
                                 const Product& product) const
      UMBRA_REQUIRES(mutex_);
  // Whether `state`'s member renders `product`, under its number or that of
  // a stint of it.
  [[nodiscard]] static bool IsOn(const MemberState& state,
                                 const Product& product);
  // Whether a member other than `state`'s renders `product`, or may move to
  // it.
  [[nodiscard]] bool HasOtherFor(const MemberState& state,
                                 const Product& product) const
      UMBRA_REQUIRES(mutex_);
  // The first open product, in their order, that `state`'s member should go
  // back to: one it may go back to, other than product `number`, with a
  // pass at hand that no other member would take; null when there is none.
  [[nodiscard]] Product* UMBRA_NULLABLE PlaceBehind(
      const MemberState& state, std::optional<std::uint32_t> number) const
      UMBRA_REQUIRES(mutex_);
  // Has `member`, of `state`, which has no product, go back to `product`:
  // a stint of it, under a number of its own, after a rebuild of its render
  // data to the product's frame when its devices hold a later one.
  void GoBack(Member& member, MemberState& state, Product& product)
      UMBRA_REQUIRES(mutex_);
  // Queues each rebuild recorded (MemberState::rebuild), until `stop`.
  void QueueRebuilds(const std::stop_token& stop)
      UMBRA_EXCLUDES(mutex_, stage_mutex_);
  // Waits until a rebuild is recorded, or `stop`.
  void AwaitRebuild(const std::stop_token& stop) UMBRA_EXCLUDES(mutex_);
  // The first member still connected with a rebuild recorded, and that
  // rebuild, which it is no longer recorded, counted as owing `change_sets`
  // more change sets; null when there is none.
  [[nodiscard]] Member* UMBRA_NULLABLE TakeRebuild(Rebuild& rebuild,
                                                   std::size_t change_sets)
      UMBRA_EXCLUDES(mutex_);
  // Whether a rebuild is recorded for a member still connected.
  [[nodiscard]] bool HasRebuildToSend() const UMBRA_REQUIRES(mutex_);
  // Queues for `member` `rebuild`, of its render data from the copy of the
  // stage, then the change sets kept after the copy's frame, each to commit
  // as its devices move to its frame. Fails the member when the copy holds
  // another frame than the rebuild's, or a change set kept does not read.
  void QueueRebuild(Member& member, const Rebuild& rebuild)
      UMBRA_REQUIRES(stage_mutex_) UMBRA_EXCLUDES(mutex_);
  // Queues for `member` the change sets kept after the copy of the stage,
  // each behind its header, to commit as its devices move to its frame.
  void QueueKept(Member& member) UMBRA_REQUIRES(stage_mutex_);
  // Queues for `member` the change set `payload` behind `header`, after
  // everything queued for it before, and gives its place in the queue
  // (Member::queued). Called under stage_mutex_, so that what every data
  // connection carries follows the order of the commits.
  static std::uint64_t Queue(Member& member,
                             const internal::ChangeSetHeader& header,
                             SharedBytes payload);
  // The next change set queued for `member`, once there is one; none once
  // `stop` is requested.
  [[nodiscard]] static std::optional<QueuedChangeSet> TakeQueued(
      Member& member, const std::stop_token& stop);
  // Sends `member`'s data connection what is queued for it, in order, until
  // `stop`, under no lock: a member that reads slowly, or not at all, holds
  // up only this thread, and its reader holds it failed once nothing goes
  // out for kSilence (Read). One it cannot be sent to is lost, and the rest
  // of its queue dropped.
  void SendQueued(Member& member, const std::stop_token& stop)
      UMBRA_EXCLUDES(mutex_);
  // Drops what is still queued for `member`, under its queue_mutex alone,
  // and gives how many change sets that was: none of them could go out.
  [[nodiscard]] static std::uint64_t DropQueue(Member& member);
  // Whether an open product after product `number` that `state`'s member
  // may move to has a pass at hand.
  [[nodiscard]] bool HasPlaceAfter(const MemberState& state,
                                   std::uint32_t number) const
      UMBRA_REQUIRES(mutex_);
  // Answers every request kept that can now be, and moves every member that
  // renders and has no product to the first open product it may render
  // with a pass at hand, recording the blocks and products in outboxes.
  void Reassign() UMBRA_REQUIRES(mutex_);
  // Answers `state`'s request kept of product `number`, its product, if
  // any and if it can be.
  void AnswerKept(MemberState& state, std::uint32_t number)
      UMBRA_REQUIRES(mutex_);
  // Moves `member`, of `state`, which has no product, to the first open
  // product it may render with a pass at hand, if any.
  void MoveOn(Member& member, MemberState& state) UMBRA_REQUIRES(mutex_);
  // Sends every member the messages recorded in its outbox (Flush).
  void FlushOutboxes() UMBRA_EXCLUDES(mutex_);
  // The members whose outbox holds messages.
  [[nodiscard]] std::vector<Member*> WithMessagesToSend()
      UMBRA_EXCLUDES(mutex_);
  // Sends `member` the messages recorded in its outbox, in order, under its
  // send_mutex and outside mutex_.
  void Flush(Member& member) UMBRA_EXCLUDES(mutex_);
  // Tells `member` the run is over.
  static void SendEnd(const Member& member);
  // Whether `member` has left the run.
  [[nodiscard]] bool HasLeft(const Member& member) UMBRA_EXCLUDES(mutex_);
  // Returns to `returns` the passes of the blocks recorded in `part` after
  // the first `taken`, and gives how many; the record keeps the first
  // `taken`, those the member's film holds.
  [[nodiscard]] static std::uint64_t ReturnBlocks(Part& part,
                                                  ReturnedPasses& returns,
                                                  std::uint64_t taken);
  // Starts the run at its first commit: waits for the joins on their way,
  // and for a worker without devices of its own, unless the render is
  // halted, then has every member still connected render it.
  void StartRun() UMBRA_REQUIRES(mutex_);
  // Whether AwaitRoomFor may reserve: see there.
  [[nodiscard]] bool HasRoom() const UMBRA_REQUIRES(mutex_);
  // Whether `state`'s member, which renders, waits for a product: it has
  // none, or none of its own at hand.
  [[nodiscard]] bool IsWaiting(const MemberState& state) const
      UMBRA_REQUIRES(mutex_);
  // Opens the product of `frame`, its films laid out as `layout`, rendered
  // from `passes`, its answers to copy requests written into `film`, and
  // gives its number. Has the coordinator's devices take from its returned
  // passes once `passes` has no new pass.
  [[nodiscard]] std::uint32_t OpenProduct(
      const device::FrameParameters& frame, const device::FilmLayout& layout,
      device::PassCounter& passes,
      device::HostFilm& film UMBRA_LIFETIME_CAPTURE_BY_THIS)
      UMBRA_EXCLUDES(mutex_);
  // Waits until product `number` is settled: every film of the members it
  // went to taken in, or not to come, and its passes spent or no worker
  // left to render one (HasWorkerToWaitFor); then closes it to members and
  // gives its films, in the order of session ids. Meanwhile, answers each
  // copy request of `copies`, if any, by `round`, into the product's film.
  // Fails with the first failure of a member of it.
  [[nodiscard]] std::expected<std::vector<TakenFilm>, core::Error> AwaitFilms(
      std::uint32_t number, const device::CopyRequest* UMBRA_NULLABLE copies,
      CopyRound& round) UMBRA_EXCLUDES(mutex_);
  // Does what `wait`, not settled, says: sends the requests for films
  // recorded, or loses the members silent on one.
  void Answer(const FilmsWait& wait) UMBRA_EXCLUDES(mutex_);
  // Waits until product `number` is settled, or a copy request of `copies`
  // has something for Render to do by `round`, at most kPoll between two
  // looks, and says what.
  [[nodiscard]] std::expected<FilmsWait, core::Error> AwaitChange(
      std::uint32_t number, const device::CopyRequest* UMBRA_NULLABLE copies,
      CopyRound& round) UMBRA_EXCLUDES(mutex_);
  // The copy request's part of AwaitChange, for `product`, by `round`: a
  // new checkpoint's request asked of the members, or the members silent on
  // it; none while it waits for answers, or there is no request. Once
  // every member asked has answered, it writes the answer into the
  // product's film.
  [[nodiscard]] std::optional<FilmsWait> LookAtCopies(
      Product& product, const device::CopyRequest* UMBRA_NULLABLE copies,
      CopyRound& round) UMBRA_REQUIRES(mutex_);
  // Writes the answer to `round`'s request, which every member asked has
  // answered, into `product`'s film, which it has, and rings the request's
  // bell (device::CopyRequest::Answered).
  void WriteAnswer(Product& product, CopyRound& round) UMBRA_REQUIRES(mutex_);
  // Whether `product`, every film of which is in, is done with: its passes
  // spent, or none a worker of it may still render or return.
  [[nodiscard]] bool IsSettled(const Product& product) const
      UMBRA_REQUIRES(mutex_);
  // Loses each member of `silent`, silent on a checkpoint's request.
  void LoseSilent(std::span<const Member* const> silent) UMBRA_EXCLUDES(mutex_);
  // `product` and its stints, open.
  [[nodiscard]] std::vector<Product*> WithStints(const Product& product) const
      UMBRA_REQUIRES(mutex_);
  // A member's part in a product or a stint, as a copy request asks it.
  struct AskedPart {
    // The member; never null.
    const Member* member = nullptr;
    // The product, or stint, it renders.
    std::uint32_t number = 0;
    // Its part in it; never null.
    Part* part = nullptr;
  };
  // The parts of the members of `product` and of its stints whose film is
  // not in, and which may still render.
  [[nodiscard]] std::vector<AskedPart> PartsToAsk(const Product& product)
      UMBRA_REQUIRES(mutex_);
  // The parts PartsToAsk asks of the members of `rendered`, `product` or a
  // stint of it.
  [[nodiscard]] std::vector<AskedPart> PartsToAskIn(const Product& product,
                                                    const Product& rendered)
      UMBRA_REQUIRES(mutex_);
  // Records in the outboxes a request for its film, `request`, to each
  // member of `product` and its stints whose film is not in.
  void AskCopies(const Product& product, std::uint64_t request)
      UMBRA_REQUIRES(mutex_);
  // Whether every member asked for its film by `request` has answered it,
  // sent its film, or can no longer render.
  [[nodiscard]] bool IsCopyAnswered(const Product& product,
                                    std::uint64_t request)
      UMBRA_REQUIRES(mutex_);
  // Whether `part` was not asked by `request`, or holds a copy that answers
  // it.
  [[nodiscard]] static bool IsPartAnswered(const Part& part,
                                           std::uint64_t request);
  // The members asked by `request` that have not answered it, and whose
  // data connection has carried nothing for kSilence since.
  [[nodiscard]] std::vector<const Member*> SilentOnCopy(const Product& product,
                                                        std::uint64_t request)
      UMBRA_REQUIRES(mutex_);
  // The films of `product` and its stints as they are now, for a copy
  // request: each member's film taken in, or else its last copy, unless it
  // is lost.
  [[nodiscard]] GatheredCopy GatherCopy(const Product& product) const
      UMBRA_REQUIRES(mutex_);
  // Adds to `gathered` the film or the last copy of the member whose state
  // is `state`, in `product` or the stint of it that `key`, the member's
  // session and the product's number, names (GatherCopy).
  static void GatherPart(const Product& product,
                         const std::pair<std::uint32_t, std::uint32_t>& key,
                         const MemberState& state, GatheredCopy& gathered);
  // Writes `copy` into `film`, laid out as `layout`, as the answer to copy
  // request `request`.
  static void WriteCopy(const GatheredCopy& copy,
                        const device::FilmLayout& layout,
                        device::HostFilm& film, std::uint64_t request);
  // Empties the film of the product that product `number` is, or is a
  // stint of, when it holds a copy of the member of session `session`,
  // whose passes go back: another device may render them, and a film
  // that holds them twice would reach a checkpoint or a display.
  void DropCopyOf(std::uint32_t session, std::uint32_t number)
      UMBRA_REQUIRES(mutex_);
  // Takes into `taken` the films of `product` and of its stints, as
  // TakeFilms does; gives whether one is still to come.
  [[nodiscard]] std::expected<bool, core::Error> TakeStintFilms(
      Product& product,
      std::map<std::pair<std::uint32_t, std::uint32_t>, TakenFilm>& taken)
      UMBRA_REQUIRES(mutex_);
  // Takes into `taken`, by session id and number, the film of every member
  // of `product` that is in, or will never come; gives whether one is still
  // to come.
  [[nodiscard]] std::expected<bool, core::Error> TakeFilms(
      Product& product,
      std::map<std::pair<std::uint32_t, std::uint32_t>, TakenFilm>& taken)
      UMBRA_REQUIRES(mutex_);
  // Takes in `film`, `member`'s of `product`: counts its passes into the
  // progress, those not reported taken yet, and holds them no more. Fails
  // when it is not laid out as the product's, or holds more passes than
  // were handed to the member.
  [[nodiscard]] static std::expected<void, core::Error> TakeIn(
      const Member& member, MemberState& state, const Product& product,
      const Film& film);
  // Gives back, as ReturnLost, the passes `state`'s member, of session
  // `session`, still holds of `product`, whose film will never come, its
  // copy dropped first (DropCopyOf); gives how many.
  [[nodiscard]] std::uint64_t ReturnUnfilmed(std::uint32_t session,
                                             MemberState& state,
                                             const Product& product)
      UMBRA_REQUIRES(mutex_);
  // Whether a worker may still render a pass of `product`: one on it, one
  // still on an earlier product that may move to it, one with passes of it
  // held, which may return them as it leaves, one that may go back to it,
  // or one catching up, which may move to it.
  [[nodiscard]] bool HasWorkerToWaitFor(const Product& product) const
      UMBRA_REQUIRES(mutex_);
  // Whether `state`'s member holds passes of `product`, handed to it in the
  // product or a stint of it and not reported taken.
  [[nodiscard]] static bool IsHoldingPassesOf(const MemberState& state,
                                              const Product& product);
  // Closes product `number`, and its stints: a late request gets an empty
  // block, and the coordinator's devices stop waiting for a block to come
  // back. Warns, when the product `rendered` without error, that passes
  // workers returned as they left are left unrendered, with no device of
  // the coordinator's to take them. Gives the numbers of the product and
  // of its stints.
  [[nodiscard]] std::vector<std::uint32_t> EndProduct(
      std::uint32_t number, const std::expected<void, core::Error>& rendered)
      UMBRA_EXCLUDES(mutex_);
  // Forgets every member's part in the products `numbers`, and its films.
  void Forget(std::span<const std::uint32_t> numbers) UMBRA_EXCLUDES(mutex_);
  // Merges `films`, of one product, laid out as `layout`, in the order of
  // their session ids, into `film`, as holding the first passes of each
  // member's blocks, as many as its film holds; leaves it with no pass when
  // they rendered none, emptying it when `written` says it holds a copy.
  // Keeps each member's figures of the product, by `passes`, in
  // render_workers_.
  [[nodiscard]] std::expected<void, core::Error> MergeFilms(
      std::span<const TakenFilm> films, const device::PassCounter& passes,
      const device::FilmLayout& layout, device::HostFilm& film,
      CopyRound::Written written) UMBRA_EXCLUDES(mutex_);
  // Gathers `films`, of one product, in the order of their session ids, the
  // films of each member's stints combined into one, and keeps each
  // member's figures of the product, by `passes`, in render_workers_.
  [[nodiscard]] GatheredFilms GatherFilms(std::span<const TakenFilm> films,
                                          const device::PassCounter& passes)
      UMBRA_EXCLUDES(mutex_);
  // Adds `film`, `session`'s, to `gathered`: combined with the last film
  // gathered when that is `session`'s too, of an earlier stint.
  static void AddFilm(std::uint32_t session, const device::FilmView& film,
                      GatheredFilms& gathered);
  // The figures of `taken`'s member in its product, whose part is `part`,
  // with `film`, its film.
  [[nodiscard]] static device::WorkerFigures FiguresOf(const TakenFilm& taken,
                                                       const Film& film,
                                                       const Part& part);
  // Ends the run for every member: tells each the run is over, waits up to
  // kGoodbyeWait for each to close its connections, then closes them and
  // joins its readers.
  void EndRun() UMBRA_EXCLUDES(mutex_);
  // Waits up to kGoodbyeWait, in all, for each of `members` to close its
  // connections.
  void AwaitGoodbyes(std::span<Member* const> members) UMBRA_EXCLUDES(mutex_);
  // Closes `member`'s connections, those still joining too, and joins its
  // threads.
  static void Disconnect(Member& member);

  // Where workers connect; never null.
  cluster::Listener* listener_;
  // See OwnDevices.
  OwnDevices own_;
  // What the members' silence is timed by; read from every reader.
  Clock clock_;
  // Held while the copy of the stage changes, and while a snapshot, a
  // rebuild or a change set is queued for a worker, so that every worker
  // receives its snapshot and the change sets after it in the order of the
  // commits; never while one is sent. Taken before a member's send_mutex
  // and mutex_, never after.
  std::mutex stage_mutex_;
  // The stage as of frame stage_frame_, which a worker that joins late
  // catches up from; never null.
  std::unique_ptr<internal::StageCopy> stage_ UMBRA_GUARDED_BY(stage_mutex_);
  // The frame the copy of the stage holds.
  std::uint32_t stage_frame_ UMBRA_GUARDED_BY(stage_mutex_) = 0;
  // A change set committed after stage_frame_, kept as it was sent.
  struct KeptChangeSet {
    // Its frame.
    std::uint32_t frame = 0;
    // Its payload, without a header, shared with the queues it was sent
    // from.
    SharedBytes payload;
  };

  // The change sets committed after stage_frame_, in order: at most the
  // one of the frame after it, as two frames at most are in progress (see
  // src/delegate/frame_render.h).
  std::deque<KeptChangeSet> kept_ UMBRA_GUARDED_BY(stage_mutex_);
  // Guards the members, their states, the run and the products.
  mutable std::mutex mutex_;
  // Woken when a worker connects, commits, catches up, takes or counts
  // passes, sends a film, leaves, fails or closes, at each commit of the
  // coordinator's, as a product opens or closes, and by the returned passes
  // when a device of the coordinator's has taken from them; waits on mutex_
  // itself.
  std::condition_variable_any changed_;
  // Rung by each product's returned passes as passes come back to it
  // (ReturnedPasses::Return), on a worker's leave, its loss or a film that
  // never came, which a device of the coordinator's comes back for
  // (device::RemoteWorkers::return_bell); it takes no lock.
  core::Bell return_bell_;
  // Every worker that joined, by session id; none is removed before the
  // destructor, so a Member* stays valid.
  std::map<std::uint32_t, std::unique_ptr<Member>> members_
      UMBRA_GUARDED_BY(mutex_);
  // The workers whose connections are open and whose join has not
  // arrived, or never did, by session id; kept, as members_ are, until
  // the destructor.
  std::map<std::uint32_t, std::unique_ptr<Member>> joining_
      UMBRA_GUARDED_BY(mutex_);
  // Those of joining_ whose join may still arrive.
  std::size_t awaited_joins_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The state of each of members_, by session id.
  std::map<std::uint32_t, std::unique_ptr<MemberState>> states_
      UMBRA_GUARDED_BY(mutex_);
  // See Run.
  Run run_ UMBRA_GUARDED_BY(mutex_) = Run::kBeforeFirstCommit;
  // See Course.
  Course course_ UMBRA_GUARDED_BY(mutex_) = Course::kRendering;
  // stage_frame_ as of its last change, for what decides under mutex_
  // alone whether a member can rebuild its render data to a frame.
  std::uint32_t staged_frame_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The commits so far: the number of the next frame.
  std::uint32_t frames_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The frame of the last product AwaitRoomFor made room for: every product
  // of an earlier frame is reserved already, while more of this frame's,
  // and of the later ones committed ahead of their products, may come.
  std::uint32_t opening_frame_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The products whose Render runs, by number.
  std::map<std::uint32_t, std::unique_ptr<Product>> products_
      UMBRA_GUARDED_BY(mutex_);
  // The frame each device of the coordinator's that RebuildTo rebuilt holds
  // until MoveForward, by device: the copy of the stage stays there.
  std::map<const device::Device*, std::uint32_t> rewound_
      UMBRA_GUARDED_BY(mutex_);
  // What AwaitRoomFor reserved, by the product's counter, until its Render.
  std::map<const device::PassCounter*, Reservation> reserved_
      UMBRA_GUARDED_BY(mutex_);
  // The number of the next product, from 0.
  std::uint32_t next_product_ UMBRA_GUARDED_BY(mutex_) = 0;
  // One entry per worker that answered the last commit, in the order of
  // their session ids: written by Commit, on its caller's thread, and read
  // by it once Commit has returned.
  std::vector<device::WorkerFigures> last_commit_workers_;
  // By the counter of each product rendered and not yet taken
  // (TakeRenderWorkers), one entry per worker whose film its Render
  // received, a worker that left mid-product with no film of it among
  // them, its passes and work 0; in the order of their session ids.
  std::map<const device::PassCounter*, std::vector<device::WorkerFigures>>
      render_workers_ UMBRA_GUARDED_BY(mutex_);
  // Accepts workers, until the destructor stops it.
  std::jthread accepting_;
  // Sends the heartbeats, until the destructor stops it.
  std::jthread beating_;
  // Sends the rebuilds, until the destructor stops it.
  std::jthread rebuilding_;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_WORKERS_H_
