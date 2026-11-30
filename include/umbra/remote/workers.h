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
// pass, the counter of sample passes and the render buffers, and workers,
// processes of umbra on other machines whose devices render for it. Each
// worker holds a replica of the render data in each of its devices, built
// from the change sets the coordinator sends it, so nothing crosses the
// network while a pass renders
// (docs/adr/0013-devices-render-from-their-own-memory.md). A run goes:
//
//   coordinator                              worker
//   accepts its two connections  ◄────────── connects, control then data
//                                ◄── join ── its host and its devices
//   for each frame:
//     change set (data)          ─────────►  its devices commit it
//                                ◄── committed ──
//     for each render product:
//       product (control)        ─────────►  its devices start, taking
//                                ◄── block request ── batches from its
//       a block from the counter ── block ─►   blocks (include/umbra/
//       ... until the counter is exhausted,     remote/blocks.h)
//       then an empty block      ── block ─►  its devices finish; it
//                                             merges their films
//                                ◄── film (data) ── one film, one count
//       merges every film in the order of session ids, then denoises
//   end of the run               ── end ───►  frees its render data
//
// and both ends send a heartbeat every second, from a thread of their own,
// on the control connection.
//
// A worker may leave the run at any time (include/umbra/remote/worker.h):
//
//                                ◄── film (data) ── the passes it rendered
//                                ◄── leave ── the passes it returns
//   returns the rest of its      ── end ───►  closes
//   blocks, as returned ranges
//
// The coordinator records the blocks it hands each worker of the product,
// in the order it sends them, which is the order the worker takes them in,
// so the passes the worker took are the first of them. On its leave it
// returns the rest of its blocks, from its own record rather than the
// worker's list, since a block may have been on its way when the worker
// left, as returned ranges, which it keeps beside the product's counter
// (include/umbra/remote/returned_passes.h). A request no pass is at hand
// for waits until a range is returned or no pass is held anywhere
// (include/umbra/remote/blocks.h); then an empty block ends the product
// for the worker. A worker that left renders nothing more of the run.
//
// The coordinator renders as it would alone, its own devices taking
// batches from the product's counter, and Workers, a device of its render,
// taking blocks from the same counter for its workers, so every pass goes
// to exactly one device of one machine. Its render waits for every
// worker's film, then merges them in the order of their session ids into
// one film, its own, which the render pass merges after its other devices':
// the coordinator's devices are session 0 and come first, then the workers
// from 1 up (see include/umbra/remote/films.h). The denoiser then runs once,
// on the coordinator, on the merged render buffers.
//
// A worker is one of the run once its join has arrived. The workers joined,
// and still connected, at the run's first commit, which waits for the joins
// on their way, render from it. A coordinator with no device of its own
// waits, at its first commit, for a worker to join.
//
// A worker may join at any time after, while the run renders. It has
// missed the change sets before it, so it first receives a snapshot of the
// stage as of the last commit (src/remote/stage_copy.h), then the change
// set of every later commit, in order, on the same data connection:
//
//   coordinator                              worker
//   ... the run renders              ◄── join ── its host and its devices
//     snapshot (data)                ─────────►  its devices commit it
//     later change sets (data)       ─────────►  and each after it
//                                    ◄── committed ── one per change set
//   once it has committed them all, the product rendering, unless its
//   counter is spent, or else the next product:
//     product (control)              ─────────►  as any worker
//
// Its blocks come from the product's counter, returned ranges first, as
// every other worker's, so a worker that joins late changes which machine
// renders a pass, not whether the pass is merged once. Its film merges in the
// order of its session id, after those of the workers before it. A commit does
// not wait for a worker that is still catching up, nor does its failure
// stop the render: it renders nothing of the run, with a warning.
//
// A run that suspends or is cancelled
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md) stops the counter
// of the product rendering (device::PassCounter::Stop), which then counts as
// spent: every worker's next request gets an empty block, so each finishes
// the blocks it holds, at most about two of kBlockTime
// (include/umbra/remote/blocks.h), and sends its film and its count as at
// the end of a product. The coordinator merges them, with the ranges of the
// passes they hold, into its own film, which a checkpoint keeps; then the
// run ends, and each worker goes back to looking for a coordinator.
//
// A worker that renders, and reports a failed commit or render, fails the
// render with an error that names it.
//
// A worker may also fail without a word: fall silent, or lose a
// connection (include/umbra/remote/liveness.h). The coordinator holds it
// failed, lost, once it has heard nothing from it for kSilence, or once
// either of its connections fails or closes before it leaves, and the
// render goes on without it:
//
//   ... the product renders          ── silence, or a connection closed
//   closes its connections; drops what still arrives, its film included
//   gives back every pass of its blocks not in a film already taken in:
//     those held, as a leave's; those it counted as taken, recalled
//
// Those passes go to the others, workers and the coordinator's devices
// alike, so each pass of the product still reaches the merge once
// (include/umbra/remote/returned_passes.h). A worker lost renders nothing
// more of the run; should it come back, it joins as a new worker, with a
// new session id, and catches up from a snapshot.

#ifndef UMBRA_REMOTE_WORKERS_H_
#define UMBRA_REMOTE_WORKERS_H_

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/worker_figures.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/returned_passes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

namespace internal {
// The answer of a worker to a commit, its request for a block, its leave,
// and the coordinator's block, laid out in src/remote/messages.h.
struct CommittedMessage;
struct BlockRequest;
struct LeaveMessage;
struct BlockMessage;
// The copy of the stage that snapshots are written from, in
// src/remote/stage_copy.h.
class StageCopy;
// The writer of a message's payload, in src/remote/wire.h.
class WireWriter;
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
// each a heartbeat every second, from another. Its name is "workers"; it is
// not counted in the frame's figures, since it is no device of the
// coordinator's. It keeps the returned passes of the product it renders,
// which the coordinator's devices take from once the product's counter has
// no new pass, and which wake its wait for the product's end.
class Workers final : public device::Device {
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

  // Applies `changes` to the copy of the stage, sends it to every worker
  // that renders this run, at the run's first commit every worker
  // connected so far, and to every worker catching up, and waits until
  // each that renders has committed it. Without devices of its own, the
  // first commit first waits for a worker, saying so on stderr. A worker
  // that fails meanwhile (liveness.h) is left out, with a warning. Fails
  // with the first error in the order of session ids, naming its worker,
  // when one that renders fails to commit.
  [[nodiscard]] std::expected<void, core::Error> Commit(
      const device::ChangeSet& changes) override;

  // Not counted: see the class.
  [[nodiscard]] bool IsCounted() const override { return false; }

  // Has every worker that renders take blocks of `passes` until none is
  // left, and every worker that catches up while some are left too, then
  // merges their films in the order of their session ids into `film`,
  // once, after the last. A worker that leaves returns the passes it did
  // not render, which the others, and the coordinator's devices once
  // `passes` has no new pass, take; a worker that fails (liveness.h) gives
  // back every pass of its blocks, its film dropped. It returns once every
  // worker the
  // product went to has sent its film and no pass is left, returned or
  // held, or once no worker can take part in the
  // product any more. A product no worker rendered a pass of leaves `film`
  // with none. `batches` stays empty: the batches are the workers'. Fails
  // with the first error, as Commit.
  [[nodiscard]] std::expected<void, core::Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override;

  // See last_commit_workers_.
  [[nodiscard]] std::vector<device::WorkerFigures> last_commit_workers()
      const override {
    return last_commit_workers_;
  }
  // See last_render_workers_.
  [[nodiscard]] std::vector<device::WorkerFigures> last_render_workers()
      const override {
    return last_render_workers_;
  }

 private:
  // One worker, as it joined, defined in src/remote/workers.cc.
  struct Member;
  // What changes of a worker during the run, defined there too.
  struct MemberState;
  // The product being rendered, while Render runs, defined there too.
  struct Product;
  // The film a worker that leaves sent before its leave, defined there
  // too.
  struct DueFilm;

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

  // Accepts workers until `stop`, each as a Member that joins, with a
  // thread of its own that runs Serve.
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
  // Admits `member` once the run's first commit has gone out: sends it the
  // snapshot of the stage, under stage_mutex_, so that the change sets of
  // later commits follow it, and the copy of the stage, which the snapshot
  // views, does not change while it goes out; a commit waits meanwhile.
  void AdmitLate(Member& member) UMBRA_EXCLUDES(mutex_, stage_mutex_);
  // The control connections of the members still connected.
  [[nodiscard]] std::vector<cluster::Connection*> OpenControls() const
      UMBRA_EXCLUDES(mutex_);
  // Reads `member`'s control connection until it closes, or the member is
  // silent for kSilence: its commits, its requests for blocks, its
  // failures and its heartbeats. Either end loses the member (Lose).
  void Read(Member& member) UMBRA_EXCLUDES(mutex_);
  // Ends the reading of `member`, whose control connection `received`
  // found closed or failed: loses it, unless it left, and marks its link
  // closed.
  void EndReading(const Member& member,
                  const std::expected<cluster::Received, core::Error>& received)
      UMBRA_EXCLUDES(mutex_);
  // The passes of a lost member's blocks of the product, once accounted
  // for.
  struct LostPasses {
    // Given back to the product's counter, held or recalled, for the
    // others.
    std::uint64_t returned = 0;
    // Counted by it, in no film, and come too late for anyone to render.
    std::uint64_t lost = 0;
  };

  // Holds `member` failed, as `why` says, unless it left or reported a
  // failure already: it renders nothing more of the run, every pass of its
  // blocks of the product rendering goes back, but those its film taken in
  // holds, and its connections are closed, so that nothing more of it is
  // read. Answers the requests kept that can now be, and warns.
  void Lose(const Member& member, std::string_view why) UMBRA_EXCLUDES(mutex_);
  // Gives back the passes of the blocks recorded in `state`, a lost
  // member's, but the first `filmed`: recalled when counted, returned when
  // held. The record keeps those its film holds.
  [[nodiscard]] LostPasses ReturnLost(MemberState& state)
      UMBRA_REQUIRES(mutex_);
  // Warns that `member` was lost, as `why` says, with `passes`.
  static void WarnLost(const Member& member, std::string_view why,
                       const LostPasses& passes);
  // Handles one message of `member`'s control connection.
  void Handle(Member& member, const cluster::Received& received)
      UMBRA_EXCLUDES(mutex_);
  // Answers `member`'s request for a block, `payload`, from the product's
  // counter, or keeps it until the counter has a pass for it or is spent;
  // answers the requests kept that can now be.
  void AnswerRequest(Member& member, std::span<const std::byte> payload)
      UMBRA_EXCLUDES(mutex_);
  // Takes `member`'s leave, `payload`: returns the rest of its blocks to the
  // product's counter, answers the requests kept that can now be, reads the
  // film it sent before the leave, unless Render has, then answers the
  // leave.
  void Leave(Member& member, std::span<const std::byte> payload)
      UMBRA_EXCLUDES(mutex_);
  // The film `member` sent before `leave`, still to read: one of the
  // product rendering, which it took passes of; none otherwise.
  [[nodiscard]] std::optional<DueFilm> FilmDue(
      const Member& member, const internal::LeaveMessage& leave)
      UMBRA_REQUIRES(mutex_);
  // Records `leave` of `member`, and gives the passes it returned.
  [[nodiscard]] std::uint64_t RecordLeave(Member& member,
                                          const internal::LeaveMessage& leave)
      UMBRA_REQUIRES(mutex_);
  // Records that `member` failed, as `failure` says, and wakes the waits.
  void Fail(const Member& member, std::string failure) UMBRA_EXCLUDES(mutex_);
  // `member`'s state.
  [[nodiscard]] MemberState& StateOf(const Member& member)
      UMBRA_REQUIRES(mutex_);
  // The members that may still render, counted: connected, and neither
  // left nor failed.
  [[nodiscard]] std::size_t OpenMembers() const UMBRA_REQUIRES(mutex_);
  // The workers that render this run, in the order of session ids; at the
  // first commit, every member still connected becomes one of them. Waits
  // first, without devices of its own, until a worker has joined.
  [[nodiscard]] std::vector<Member*> Renderers() UMBRA_REQUIRES(mutex_);
  // How `member` answered the commit, once it has: nothing to say when it
  // committed, left or was lost; its failure otherwise.
  [[nodiscard]] std::expected<void, core::Error> CommitOf(const Member& member)
      UMBRA_REQUIRES(mutex_);
  // Sends `member` the change set of `parts`; loses it when it cannot.
  void SendChangeSetTo(const Member& member,
                       std::span<const std::span<const std::byte>> parts)
      UMBRA_EXCLUDES(mutex_);
  // Waits until each of `members` has answered the commit, and gives the
  // first failure, in their order.
  [[nodiscard]] std::expected<void, core::Error> AwaitCommits(
      std::span<Member* const> members) UMBRA_EXCLUDES(mutex_);
  // Records product `number`, of `frame`, its films laid out as `layout`,
  // rendered from `passes`, as the one rendering, going to every worker
  // that renders, and gives them. Has the coordinator's devices take from
  // the product's returned passes, kept anew, once `passes` has no new pass.
  [[nodiscard]] std::vector<Member*> StartProduct(
      std::uint32_t number, const device::FrameParameters& frame,
      const device::FilmLayout& layout, device::PassCounter& passes)
      UMBRA_EXCLUDES(mutex_);
  // Sends product `number`, of `frame`, to each of `members`; one that has
  // left is skipped, and one it cannot be sent to is lost.
  void SendProduct(std::span<Member* const> members, std::uint32_t number,
                   const device::FrameParameters& frame) UMBRA_EXCLUDES(mutex_);
  // Waits for the film of product `number` of every member it goes to,
  // those that join it while it renders too, as ReceiveFilm, until NextFilm
  // finds the product settled, and gives those members, in the order of
  // session ids. Fails with the first film that fails.
  [[nodiscard]] std::expected<std::vector<Member*>, core::Error> ReceiveFilms(
      std::uint32_t number, const device::FilmLayout& layout)
      UMBRA_EXCLUDES(mutex_);
  // The end of a product, in one wait on changed_: the first member the
  // product goes to whose session is not in `received`, as soon as there
  // is one; null once the product is settled, when its passes are spent or
  // no worker can take part in it any more (HasWorkerToWaitFor), and then
  // it marks the product settled, so that no member joins it. A device of
  // the coordinator's wakes the wait once it has taken from the returned
  // passes, or found none; Workers itself wakes it when a block is handed
  // out or counted, a member catches up, leaves, fails or closes.
  [[nodiscard]] Member* UMBRA_NULLABLE
  NextFilm(const std::vector<std::uint32_t>& received) UMBRA_EXCLUDES(mutex_);
  // The first member the product goes to whose session is not in
  // `received`, or null.
  [[nodiscard]] Member* UMBRA_NULLABLE PendingFilm(
      const std::vector<std::uint32_t>& received) const UMBRA_REQUIRES(mutex_);
  // Whether a worker may still take part in the product, so that its
  // counter may yet be spent by a worker: one it goes to that still renders
  // it, connected and not failed, which may return passes as it leaves, or
  // one catching up, connected and not failed, which may join it.
  [[nodiscard]] bool HasWorkerToWaitFor() const UMBRA_REQUIRES(mutex_);
  // The members a change set goes to.
  struct Receivers {
    // Those that render, which the commit waits for, in the order of
    // session ids.
    std::vector<Member*> renderers;
    // Those, then the members catching up still connected.
    std::vector<Member*> all;
  };

  // Counts the change set of a commit as owed by every member that renders,
  // at the run's first commit after StartRun, and by every member catching
  // up still connected, and gives them.
  [[nodiscard]] Receivers OweChangeSet() UMBRA_EXCLUDES(mutex_);
  // Waits for `member`'s film of product `number`, laid out as `layout`,
  // unless the reader of its leave has read it, and counts its passes into
  // the product's progress; drops it, as of no pass, when the member was
  // lost meanwhile. Fails when the film holds more passes than were handed
  // to the member.
  [[nodiscard]] std::expected<void, core::Error> ReceiveFilm(
      Member& member, std::uint32_t number, const device::FilmLayout& layout)
      UMBRA_EXCLUDES(mutex_);
  // Has `member`'s film of product `number`, laid out as `layout`, in the
  // member: reads it, as ReadFilm, under its film_mutex, unless it is
  // there already.
  [[nodiscard]] std::expected<void, core::Error> EnsureFilm(
      Member& member, std::uint32_t number, const device::FilmLayout& layout)
      UMBRA_EXCLUDES(mutex_);
  // Reads `member`'s film of product `number`, laid out as `layout`, from
  // its data connection, into the member, under its film_mutex, which the
  // caller holds: of no pass when its connection closes (EndWithoutFilm).
  [[nodiscard]] std::expected<void, core::Error> ReadFilm(
      Member& member, std::uint32_t number, const device::FilmLayout& layout)
      UMBRA_EXCLUDES(mutex_);
  // What `member` said failed, as an error naming it, if it did.
  [[nodiscard]] std::optional<core::Error> FailureOf(const Member& member)
      UMBRA_EXCLUDES(mutex_);
  // Ends the run for every member: tells each the run is over, waits up to
  // kGoodbyeWait for each to close its connections, then closes them and
  // joins its reader.
  void EndRun() UMBRA_EXCLUDES(mutex_);
  // Tells `member` the run is over.
  static void SendEnd(const Member& member);
  // Waits up to kGoodbyeWait, in all, for each of `members` to close its
  // connections.
  void AwaitGoodbyes(std::span<Member* const> members) UMBRA_EXCLUDES(mutex_);
  // Closes `member`'s connections, those still joining too, and joins its
  // thread.
  static void Disconnect(Member& member);
  // Records that `member`'s connections closed, and wakes the waits.
  void MarkClosed(const Member& member) UMBRA_EXCLUDES(mutex_);
  // Records `member`'s answer to a change set, `committed`, and wakes the
  // waits. A member catching up that has now committed every change set
  // sent to it renders from then on: the product rendering, which is sent
  // it, when its counter has passes left, or else the next.
  void RecordCommitted(
      Member& member,
      std::expected<internal::CommittedMessage, core::Error> committed)
      UMBRA_EXCLUDES(mutex_);
  // Whether a member catching up has caught up, and what it renders first.
  enum class CaughtUp : std::uint8_t {
    // It has not: it is not catching up, or has a change set to answer, or
    // failed one.
    kNo,
    // It renders the product rendering, which is written for it.
    kProductRendering,
    // The product rendering has no pass left: it renders from the next.
    kNextProduct,
    // It failed a change set, or its answer was unreadable: it renders
    // nothing of the run.
    kFailed,
  };

  // Makes `member` one that renders when it was catching up and has
  // answered, well, every change set it was sent, and then one of the
  // members the product rendering goes to, unless its counter is spent or
  // it is settled, writing the product into `out`. Records a failure of
  // the member when its last answer is one.
  [[nodiscard]] CaughtUp CatchUp(Member& member, internal::WireWriter& out)
      UMBRA_REQUIRES(mutex_);
  // The block that answers `member`'s `request`, from the product's
  // counter, after counting the passes it has taken into the progress;
  // empty when it renders no product of that number, or the counter is
  // spent. None when the request is to wait, kept in the member's state.
  [[nodiscard]] std::optional<device::PassBatch> HandBlock(
      const Member& member, const internal::BlockRequest& request)
      UMBRA_REQUIRES(mutex_);
  // A block of `wanted` passes for `state`'s worker, recorded in its state:
  // empty once the counter is spent, none while it has no pass at hand
  // but may get one back.
  [[nodiscard]] std::optional<device::PassBatch> TakeFor(MemberState& state,
                                                         std::uint32_t wanted)
      UMBRA_REQUIRES(mutex_);
  // Counts the passes of the product `state`'s worker says it has taken,
  // `taken` in all, into the counter, each once; records a failure of the
  // worker when it says it took more than it was handed.
  void CountTaken(MemberState& state, std::uint64_t taken)
      UMBRA_REQUIRES(mutex_);
  // Answers every request kept that the product's counter can now answer.
  void AnswerKept() UMBRA_REQUIRES(mutex_);
  // Sends every member the blocks recorded in its outbox (Flush).
  void FlushBlocks() UMBRA_EXCLUDES(mutex_);
  // The members whose outbox holds blocks.
  [[nodiscard]] std::vector<Member*> WithBlocksToSend() UMBRA_EXCLUDES(mutex_);
  // Sends `member` the blocks recorded in its outbox, in order, under its
  // send_mutex and outside mutex_.
  void Flush(Member& member) UMBRA_EXCLUDES(mutex_);
  // Sends `member` `block`.
  static void SendBlock(const Member& member,
                        const internal::BlockMessage& block);
  // Whether `member` has left the run.
  [[nodiscard]] bool HasLeft(const Member& member) UMBRA_EXCLUDES(mutex_);
  // Returns to the product's counter the passes of the blocks recorded in
  // `state` after the first `taken`, and gives how many; the record keeps
  // the first `taken`, those the member's film holds.
  [[nodiscard]] std::uint64_t ReturnBlocks(MemberState& state,
                                           std::uint64_t taken)
      UMBRA_REQUIRES(mutex_);
  // The end of `member`'s film of a product, whose data connection closed
  // before one came: of no pass, and the member lost unless it left.
  void EndWithoutFilm(Member& member) UMBRA_EXCLUDES(mutex_);
  // Forgets the product, numbered `number`: a late request gets an empty
  // block, and the coordinator's devices stop waiting for a block to come
  // back. Warns, when the product `rendered` without error, that passes
  // workers returned as they left are left unrendered, with no device of
  // the coordinator's to take them.
  void EndProduct(std::uint32_t number,
                  const std::expected<void, core::Error>& rendered)
      UMBRA_EXCLUDES(mutex_);
  // Starts the run at its first commit: waits for the joins on their way,
  // and for a worker without devices of its own, then has every member
  // still connected render it.
  void StartRun() UMBRA_REQUIRES(mutex_);
  // Sends the change set of `parts` to each of `members` at once; one it
  // cannot be sent to is lost.
  void SendChangeSet(std::span<Member* const> members,
                     std::span<const std::span<const std::byte>> parts)
      UMBRA_EXCLUDES(mutex_);
  // Keeps the figures of `members`, whose films Render received, into
  // last_render_workers_: the difference of their counters since they
  // joined the product, the passes and the render time their films give.
  // A member lost during the product is left out: its film was dropped.
  void RecordRendered(std::span<Member* const> members) UMBRA_EXCLUDES(mutex_);
  // The passes the films of `members` hold: of each, the first passes of
  // the blocks recorded for it, as many as its film holds.
  [[nodiscard]] device::PassRanges RangesOf(std::span<Member* const> members)
      UMBRA_EXCLUDES(mutex_);
  // Merges the films of `members`, laid out as `layout`, in the order of
  // their session ids, into `film`, as holding the passes of `ranges`;
  // leaves it with no pass when they rendered none.
  [[nodiscard]] static std::expected<void, core::Error> MergeFilms(
      std::span<Member* const> members, const device::PassRanges& ranges,
      const device::FilmLayout& layout, device::HostFilm& film);

  // Where workers connect; never null.
  cluster::Listener* listener_;
  // See OwnDevices.
  OwnDevices own_;
  // What the members' silence is timed by; read from every reader.
  Clock clock_;
  // Held while the copy of the stage changes, and while a snapshot or a
  // change set goes out, so that every worker receives its snapshot and
  // the change sets after it in the order of the commits. Taken before
  // mutex_, never after.
  std::mutex stage_mutex_;
  // The stage as of the last commit, which a worker that joins late
  // catches up from; never null.
  std::unique_ptr<internal::StageCopy> stage_ UMBRA_GUARDED_BY(stage_mutex_);
  // Guards the members, their states, the run and the product.
  mutable std::mutex mutex_;
  // Woken when a worker connects, commits, catches up, takes or counts
  // passes, leaves, fails or closes, and by the returned passes when a
  // device of the coordinator's has taken from them; waits on mutex_
  // itself.
  std::condition_variable_any changed_;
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
  // The product Render renders, while it does; null otherwise.
  std::unique_ptr<Product> product_ UMBRA_GUARDED_BY(mutex_);
  // The returned passes of the last product Render started, kept until the
  // next starts: the coordinator's devices may still take from them after
  // Render has returned, until the render pass's own render returns. Called
  // only while product_ is not null, since its counter ends with the
  // product. Null before the first product. Its members take a lock of
  // their own, after mutex_ when both are held.
  std::unique_ptr<ReturnedPasses> returns_ UMBRA_GUARDED_BY(mutex_);
  // The number of the next product, from 0; Render's alone.
  std::uint32_t next_product_ = 0;
  // One entry per worker that answered the last commit, in the order of
  // their session ids: written by Commit, on its caller's thread, and read
  // by it once Commit has returned.
  std::vector<device::WorkerFigures> last_commit_workers_;
  // One entry per worker whose film the last render received, a worker
  // that left mid-product with no film of it among them, its passes and
  // work 0; in the order of their session ids, written by Render and read
  // as last_commit_workers_ is.
  std::vector<device::WorkerFigures> last_render_workers_;
  // Accepts workers, until the destructor stops it.
  std::jthread accepting_;
  // Sends the heartbeats, until the destructor stops it.
  std::jthread beating_;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_WORKERS_H_
