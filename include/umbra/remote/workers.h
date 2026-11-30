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
//   blocks to the counter
//
// The coordinator records the blocks it hands each worker of the product,
// in the order it sends them, which is the order the worker takes them in,
// so the passes the worker took are the first of them. On its leave it
// returns to the product's counter the rest of its blocks, from its own
// record rather than the worker's list, since a block may have been on its
// way when the worker left. A request the counter has no pass for waits
// until a range is returned or no pass is held anywhere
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
// A worker is one of the run once its join has arrived. The workers that
// render are those joined, and still connected, at the run's first commit,
// which waits for the joins on their way:
// a worker that joins later stays connected and renders nothing of this
// run, since it has missed the change sets before it. A coordinator with no
// device of its own waits, at its first commit, for a worker to join.
// A worker that fails a commit or a render, or whose connections close
// during the run without leaving it, fails the render with an error that
// names it.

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

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// How often each end of a distributed render sends a heartbeat on its
// control connection: a constant of umbra's, not an option
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
inline constexpr std::chrono::seconds kHeartbeatInterval{1};

namespace internal {
// The answer of a worker to a commit, its request for a block, its leave,
// and the coordinator's block, laid out in src/remote/messages.h.
struct CommittedMessage;
struct BlockRequest;
struct LeaveMessage;
struct BlockMessage;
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
// coordinator's.
class Workers final : public device::Device {
 public:
  // Accepts the workers that connect through `listener`, which outlives
  // it, for a coordinator with `own` devices.
  static std::unique_ptr<Workers> Start(cluster::Listener& listener,
                                        OwnDevices own);

  // Takes `listener` and `own`; Start is the way to build one, and this is
  // public only for std::make_unique.
  Workers(cluster::Listener& listener UMBRA_LIFETIME_CAPTURE_BY_THIS,
          OwnDevices own);
  // Ends the run: stops accepting, tells every worker the run is over,
  // waits a little for each to close its connections, then closes them.
  ~Workers() override;
  Workers(const Workers&) = delete;
  Workers& operator=(const Workers&) = delete;
  Workers(Workers&&) = delete;
  Workers& operator=(Workers&&) = delete;

  // "workers".
  [[nodiscard]] std::string_view name() const override { return "workers"; }

  // Sends `changes` to every worker that renders this run, at the run's
  // first commit every worker connected so far, and waits until each has
  // committed it. Without devices of its own, the first commit first waits
  // for a worker, saying so on stderr. Fails with the first error in the
  // order of session ids, naming its worker, when one fails to commit or
  // its connections close.
  [[nodiscard]] std::expected<void, core::Error> Commit(
      const device::ChangeSet& changes) override;

  // Not counted: see the class.
  [[nodiscard]] bool IsCounted() const override { return false; }

  // Has every worker that renders take blocks of `passes` until none is
  // left, then merges their films in the order of their session ids into
  // `film`, once, after the last. A worker that leaves returns the passes
  // it did not render to `passes`, for the others and the coordinator's
  // devices to take. A product no worker rendered a pass of leaves `film`
  // with none. `batches` stays empty: the batches are the workers'. Fails
  // with the first error, as Commit.
  [[nodiscard]] std::expected<void, core::Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override;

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
    // The first commit has gone out: a worker that connects now renders
    // nothing of the run.
    kCommitted,
  };

  // Accepts workers until `stop`, each as a Member that joins, with a
  // thread of its own that runs Serve.
  void Accept(const std::stop_token& stop) UMBRA_EXCLUDES(mutex_);
  // Admits `member` once its join has arrived, then reads its control
  // connection; refuses it, with a warning, when no join arrives within
  // kJoinWait, or before `stop`.
  void Serve(Member& member, const std::stop_token& stop)
      UMBRA_EXCLUDES(mutex_);
  // Moves `member`, whose join has arrived, from joining_ to members_, as
  // a worker that renders the run when the run's first commit is still to
  // come, and says so on stderr.
  void Admit(Member& member) UMBRA_EXCLUDES(mutex_);
  // The control connections of the members still connected.
  [[nodiscard]] std::vector<cluster::Connection*> OpenControls() const
      UMBRA_EXCLUDES(mutex_);
  // Reads `member`'s control connection until it closes: its commits, its
  // requests for blocks, its failures and its heartbeats.
  void Read(Member& member) UMBRA_EXCLUDES(mutex_);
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
  [[nodiscard]] std::vector<Member*> Renderers() UMBRA_EXCLUDES(mutex_);
  // Waits until each of `members` has answered the commit, and gives the
  // first failure, in their order.
  [[nodiscard]] std::expected<void, core::Error> AwaitCommits(
      std::span<Member* const> members) UMBRA_EXCLUDES(mutex_);
  // Sends product `number`, of `frame`, to each of `members`; one that has
  // left is skipped.
  [[nodiscard]] std::expected<void, core::Error> SendProduct(
      std::span<Member* const> members, std::uint32_t number,
      const device::FrameParameters& frame) UMBRA_EXCLUDES(mutex_);
  // Waits for the film of product `number` of each of `members`, in their
  // order, as ReceiveFilm.
  [[nodiscard]] std::expected<void, core::Error> ReceiveFilms(
      std::span<Member* const> members, std::uint32_t number,
      const device::FilmLayout& layout, device::PassCounter& passes)
      UMBRA_EXCLUDES(mutex_);
  // Waits for `member`'s film of product `number`, laid out as `layout`,
  // unless the reader of its leave has read it, and counts its passes into
  // `passes`' progress. Fails when the film holds more passes than were
  // handed to the member.
  [[nodiscard]] std::expected<void, core::Error> ReceiveFilm(
      Member& member, std::uint32_t number, const device::FilmLayout& layout,
      device::PassCounter& passes) UMBRA_EXCLUDES(mutex_);
  // Has `member`'s film of product `number`, laid out as `layout`, in the
  // member: reads it, as ReadFilm, under its film_mutex, unless it is
  // there already.
  [[nodiscard]] std::expected<void, core::Error> EnsureFilm(
      Member& member, std::uint32_t number, const device::FilmLayout& layout)
      UMBRA_EXCLUDES(mutex_);
  // Reads `member`'s film of product `number`, laid out as `layout`, from
  // its data connection, into the member, under its film_mutex, which the
  // caller holds: none when its connection closes after it left, a
  // failure when it closes otherwise.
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
  // Records `member`'s answer to the commit, `committed`, and wakes the
  // waits.
  void RecordCommitted(
      const Member& member,
      std::expected<internal::CommittedMessage, core::Error> committed)
      UMBRA_EXCLUDES(mutex_);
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
  // Waits until `member` has left the run or its connections have closed:
  // its leave, on the control connection, arrives before they close.
  void AwaitLeftOrClosed(const Member& member) UMBRA_EXCLUDES(mutex_);
  // Whether `member` has left the run.
  [[nodiscard]] bool HasLeft(const Member& member) UMBRA_EXCLUDES(mutex_);
  // Whether `member`, whose connection failed or closed, has left the run:
  // waits first until its control connection has said so or closed.
  [[nodiscard]] bool HasLeftAfterWaiting(const Member& member)
      UMBRA_EXCLUDES(mutex_);
  // Returns to the product's counter the passes of the blocks recorded in
  // `state` after the first `taken`, and gives how many.
  [[nodiscard]] std::uint64_t ReturnBlocks(MemberState& state,
                                           std::uint64_t taken)
      UMBRA_REQUIRES(mutex_);
  // The end of `member`'s film of a product, whose data connection closed
  // before one came: of no pass when the member left, a failure otherwise.
  [[nodiscard]] std::expected<void, core::Error> EndWithoutFilm(Member& member)
      UMBRA_EXCLUDES(mutex_);
  // Forgets the product, numbered `number`, of `passes`: a late request
  // gets an empty block, and the coordinator's devices stop waiting for a
  // block to come back. Warns, when the product `rendered` without error,
  // that passes workers returned as they left are left unrendered, with
  // no device of the coordinator's to take them.
  void EndProduct(std::uint32_t number, device::PassCounter& passes,
                  const std::expected<void, core::Error>& rendered)
      UMBRA_EXCLUDES(mutex_);
  // Once every film of the product is in, waits until no worker of
  // `members` that still renders it can return a pass: the counter is
  // spent, or each has left, closed or failed, so that a leave on its way
  // has returned its passes before the product ends.
  void AwaitSettled(std::span<Member* const> members,
                    device::PassCounter& passes) UMBRA_EXCLUDES(mutex_);
  // Starts the run at its first commit: waits for the joins on their way,
  // and for a worker without devices of its own, then has every member
  // still connected render it.
  void StartRun() UMBRA_REQUIRES(mutex_);
  // Sends the change set of `parts` to each of `members` at once, and
  // gives each one's result, in their order; one that left as it was sent
  // counts as sent.
  [[nodiscard]] std::vector<std::expected<void, core::Error>> SendChangeSet(
      std::span<Member* const> members,
      std::span<const std::span<const std::byte>> parts) UMBRA_EXCLUDES(mutex_);
  // Merges the films of `members`, laid out as `layout`, in the order of
  // their session ids, into `film`; leaves it with no pass when they
  // rendered none.
  [[nodiscard]] static std::expected<void, core::Error> MergeFilms(
      std::span<Member* const> members, const device::FilmLayout& layout,
      device::HostFilm& film);

  // Where workers connect; never null.
  cluster::Listener* listener_;
  // See OwnDevices.
  OwnDevices own_;
  // Guards the members, their states, the run and the product.
  mutable std::mutex mutex_;
  // Woken when a worker connects, commits, fails or closes; waits on
  // mutex_ itself.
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
  // The number of the next product, from 0; Render's alone.
  std::uint32_t next_product_ = 0;
  // Accepts workers, until the destructor stops it.
  std::jthread accepting_;
  // Sends the heartbeats, until the destructor stops it.
  std::jthread beating_;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_WORKERS_H_
