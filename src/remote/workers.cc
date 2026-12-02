// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator drives its workers; the run is explained in
// include/umbra/remote/workers.h.
//
// 1. A thread accepts the workers that connect, each as a Member with two
//    threads of its own: one waits for its join, admits it, as a worker
//    that renders the run when it joined before the first commit, then
//    reads its control connection until it closes; the other reads its
//    data connection, keeping each film that arrives in the member's state
//    under the lock, by product, until that product's render takes it in.
//    Another thread sends every member a heartbeat each second.
// 2. Each member also has a queue of what goes out on its data connection,
//    and a third thread that sends it, in order, under no lock, so that a
//    member that reads slowly, or not at all, holds up only that thread.
//    What is queued is queued under the stage lock, which so orders the
//    snapshots, the rebuilds and the change sets on every data connection;
//    it is never held while one is sent. The member's control reader
//    watches the sends: once something is to go out and the data
//    connection's count of bytes sent has stood still for kSilence, the
//    member is lost, which closes its connections and so ends the send. A
//    send that fails loses the member, and drops the rest of its queue.
// 3. A member admitted after the first commit catches up: under the stage
//    lock, it is counted as owed one change set, and the snapshot of the
//    copy of the stage, as of the oldest frame in progress, is queued to
//    commit at once, the first change set's bytes or bytes of its own (see
//    src/remote/stage_copy.h), then the change sets kept after it. Its
//    silence is timed from its join.
// 4. Commit takes the stage lock, numbers its frame, and counts it owed by
//    the members that render and those catching up: to commit at once by a
//    member sent no product yet while no product of an earlier frame is
//    open, reserved, or still to be reserved (the frame AwaitRoomFor is on
//    is earlier), with its frame by the others. It writes it once, into
//    bytes that the change set kept and every member's queue share, queues
//    it for each behind a header of its own, and applies to the copy of the
//    stage what may be applied. Outside the lock, it waits until it has
//    gone out to each member that renders, or that member is lost, and
//    keeps each one's figures of the send; a member catching up is not
//    waited for. It waits for no answer: a member's devices commit it as
//    they move to its frame.
// 5. Before each product, the pipeline's thread waits in AwaitRoomFor until
//    a member that renders has no pass of its products at hand, or none is
//    open, and reserves the product's number and the frame it is given,
//    which may be before the last commit's. Render then opens
//    the product, with its returned passes, which follow its counter, and
//    has every member that can move to it do so.
// 6. Whatever may change where a member stands, a request, a leave, a
//    loss, a member caught up or a product opened or closed, ends in
//    Reassign, under the lock: a member with a request kept takes a block of
//    its product if it has a pass at hand, an empty block when its product
//    is spent or another product it may render or go back to has a pass at
//    hand, or keeps waiting otherwise; a member with no product moves to
//    the first open product after its last that has a pass at hand, of a
//    frame it holds or the next. Each block and product is recorded in the
//    member's outbox, which is sent, once the lock is released, under the
//    member's send lock, in the order recorded: an empty block for a
//    product, then the next product.
// 7. With no device of the coordinator's own, a member with no product
//    first goes back to a product it passed that has a pass at hand, its
//    returned passes, when no other member is on it or may move to it: the
//    oldest such product, of its own frame, the one before, or the frame
//    the copy of the stage holds. It renders it as a stint, a product of a
//    number of its own that shares the product's counter and returned
//    passes, which only it joins. When the product's frame is before its
//    devices', a rebuild is recorded, which a thread of its own writes and
//    queues under the stage lock: the copy of the stage, with every id the
//    member's devices hold removed, to commit at once, then the change sets
//    kept after it again, each with its frame. Its devices hold the product's
//    frame before they take its blocks, and move forward again with the
//    products after it.
// 8. Render then waits, on changed_, looking again every kPoll, until every
//    member the product and its stints went to has its film in, or was
//    lost, and the passes are spent or no worker can render one of them any
//    more. Meanwhile, at each look, a checkpoint's copy request newer than
//    the last it answered is recorded in the outboxes, as a film request to
//    every member on the product or a stint of it whose film is not in, with
//    the time and the bytes its data connection had received; the reader of
//    each data connection keeps the copy that answers as the member's last;
//    once every member asked has answered, sent its film, or can no longer
//    render, the films taken in and the last copies of the others, but the
//    lost, are gathered under the lock, and merged outside it into Render's
//    film with their ranges, stamped with the request; a member asked whose
//    data connection has received nothing for kSilence is lost. Then it closes
//    the product and its stints, so a late request gets an empty block,
//    takes the films in, holding their passes no more, combines each member's
//    films of the product into one, merges them in the order of session ids
//    into its own, keeps each member's figures by the product's counter,
//    and forgets the member's part in it.
// 9. A leave makes the member one that left. Of the blocks recorded for it
//    in the product it rendered last, the first passes, as many as it says
//    it took, are counted as taken, held until its film is taken in, and
//    the rest are returned ranges.
//    The leave is answered with the end of the run, after which the member
//    closes, once every film it still owes has arrived: of the products it
//    asked blocks of, which it sent before the leave. Its close may then
//    reset the connection, but drops nothing still to be read. A leave
//    read before the member was lost, and handled after, changes nothing:
//    the member stays lost.
// 10. A member is lost when its reader finds its control connection
//     closed, or nothing waiting and nothing heard for kSilence since its
//     join or its last message, or something to send it and no byte of it
//     sent for kSilence; when its data connection closes before it left; or
//     when a send to it fails. Under the lock, unless it left or
//     the run has ended, it becomes one lost, and gives back, in each
//     product open, the passes of its blocks after those of a film taken
//     in, which are still held, as a leave does, those it reported taken
//     taken off the progress first. Its connections are closed, so that
//     its readers end, and a send blocked on them returns. A film of a
//     member lost is dropped.
// 11. Halt marks the render halted, under the lock, and wakes the waits on
//     changed_ that look at it: StartRun's, RecordSent's and AwaitRoomFor's.
// 12. The destructor stops its threads, sends every member the end of the
//     run, waits up to kGoodbyeWait for each to close its connections,
//     then closes them and joins its readers and its sender.

#include "umbra/remote/workers.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "change_set_wire.h"
#include "messages.h"
#include "stage_copy.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/worker_figures.h"
#include "umbra/remote/films.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/returned_passes.h"
#include "wire.h"

namespace umbra::remote {

namespace {

using cluster::MessageKind;
using core::Error;
using core::ErrorCode;
using internal::kPoll;

// How long the end of a run waits for the workers to close their
// connections once told, before it closes them: a closed connection with
// bytes unread resets, and could drop the end on its way.
constexpr std::chrono::seconds kGoodbyeWait{2};

// How long the coordinator waits for a worker's join once its connections
// are open: a worker sends it first, at once, so a peer that sends none
// within it is no worker of umbra's.
constexpr std::chrono::seconds kJoinWait{5};

// The join that `received` holds, the first message of a worker.
std::expected<internal::JoinMessage, Error> JoinIn(
    const cluster::Received& received) {
  if (received.kind != MessageKind::kJoin) {
    return std::unexpected(
        Error(ErrorCode::kOutOfRange,
              std::format("it sent a {} message before its join",
                          cluster::MessageKindName(received.kind))));
  }
  return internal::ReadJoin(received.payload);
}

// The join `control` sends first, waited for up to kJoinWait, or until
// `stop`.
std::expected<internal::JoinMessage, Error> AwaitJoin(
    cluster::Connection& control, const std::stop_token& stop) {
  const auto deadline = std::chrono::steady_clock::now() + kJoinWait;
  while (!stop.stop_requested() &&
         std::chrono::steady_clock::now() < deadline) {
    const auto received = control.Receive(kPoll);
    if (!received.has_value()) {
      return std::unexpected(received.error());
    }
    if (received->status == cluster::ReceiveStatus::kClosed) {
      return std::unexpected(Error(ErrorCode::kUnavailable,
                                   "its connections closed before its join"));
    }
    if (received->status == cluster::ReceiveStatus::kMessage) {
      return JoinIn(*received);
    }
  }
  return std::unexpected(
      Error(ErrorCode::kUnavailable, "it sent no join in time"));
}

// `names`, separated by commas, for messages.
std::string Listed(std::span<const std::string> names) {
  std::string listed;
  for (const std::string& name : names) {
    listed += listed.empty() ? name : ", " + name;
  }
  return listed;
}

// What a member's two connections have carried, as a phase starts or ends.
struct LinkCounters {
  // Bytes sent to it and received from it.
  std::uint64_t sent_bytes = 0;
  std::uint64_t received_bytes = 0;
  // Time spent sending and receiving them.
  std::chrono::nanoseconds network{0};
  // TCP segments sent to it, and of them those sent again; 0 over a
  // transport in memory.
  std::uint64_t segments_sent = 0;
  // See segments_sent.
  std::uint64_t segments_retransmitted = 0;
  // The ceilings of its data connection's send and receive buffers on this
  // machine; none over a transport in memory.
  std::optional<std::uint64_t> send_buffer_ceiling;
  // See send_buffer_ceiling.
  std::optional<std::uint64_t> receive_buffer_ceiling;
};

// The counters of `control` and `data` together, the buffers' ceilings
// those of `data`. Reads each link's state: a few system calls per member.
LinkCounters CountersOf(const cluster::Connection& control,
                        const cluster::Connection& data) {
  LinkCounters counters;
  for (const cluster::Connection* connection : {&control, &data}) {
    const cluster::ConnectionFigures figures = connection->figures();
    counters.sent_bytes += figures.sent_bytes;
    counters.received_bytes += figures.received_bytes;
    counters.network += figures.send_time + figures.receive_time;
    if (const auto link = connection->link(); link.has_value()) {
      counters.segments_sent += link->segments_sent;
      counters.segments_retransmitted += link->segments_retransmitted;
      counters.send_buffer_ceiling = link->send_buffer_ceiling;
      counters.receive_buffer_ceiling = link->receive_buffer_ceiling;
    }
  }
  return counters;
}

// Sets the network figures of `figures` to what crossed between `start`
// and `end`, and the buffers' ceilings to those at `end`.
void SetNetwork(const LinkCounters& start, const LinkCounters& end,
                device::WorkerFigures& figures) {
  figures.sent_bytes = end.sent_bytes - start.sent_bytes;
  figures.received_bytes = end.received_bytes - start.received_bytes;
  figures.network = end.network - start.network;
  figures.segments_sent = end.segments_sent - start.segments_sent;
  figures.segments_retransmitted =
      end.segments_retransmitted - start.segments_retransmitted;
  figures.buffer_wanted = static_cast<std::uint64_t>(cluster::kDataBufferBytes);
  figures.send_buffer_ceiling = end.send_buffer_ceiling;
  figures.receive_buffer_ceiling = end.receive_buffer_ceiling;
}

// The passes of `block` whose places among a worker's passes of the product
// fall in [from, until), the block's first pass being the `start`th: blocks
// count a worker's passes in the order they were sent.
device::PassBatch Slice(const device::PassBatch& block, std::uint64_t start,
                        std::uint64_t from, std::uint64_t until) {
  const std::uint64_t end = start + block.size();
  const std::uint64_t first = std::clamp(from, start, end);
  const std::uint64_t last = std::clamp(until, first, end);
  return {
      .first = block.first + static_cast<std::uint32_t>(first - start),
      .end = block.first + static_cast<std::uint32_t>(last - start),
  };
}

// Adds to `ranges` the first `passes` passes of `blocks`, in their order.
void AddFirstPasses(std::span<const device::PassBatch> blocks,
                    std::uint64_t passes, device::PassRanges& ranges) {
  for (const device::PassBatch& block : blocks) {
    if (passes == 0) {
      return;
    }
    const auto taken = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(passes, block.size()));
    ranges.Add({.first = block.first, .end = block.first + taken});
    passes -= taken;
  }
}

// Adds to `into`, a member's figures of a product, `stint`, its figures of a
// later stint of the product: their passes, work and render times. The
// network figures stay `into`'s, which run from its first stint's start to
// now, over the later stint too.
void AddStint(const device::WorkerFigures& stint, device::WorkerFigures& into) {
  into.passes += stint.passes;
  into.work += stint.work;
  into.rendering.resize(std::max(into.rendering.size(), stint.rendering.size()),
                        std::chrono::nanoseconds(0));
  for (std::size_t index = 0; index < stint.rendering.size(); ++index) {
    into.rendering.at(index) += stint.rendering.at(index);
  }
}

// The ids a device holds once it has committed the frame `stage` holds,
// then each change set of `kept`, those kept after it in order, up to frame
// `frame`. Fails when one does not read.
template <typename Kept>
std::expected<internal::StageCopy::HeldIds, Error> HeldAfter(
    internal::StageCopy& stage, const Kept& kept, std::uint32_t frame) {
  std::vector<internal::ReceivedChangeSet> read;
  for (const auto& later : kept) {
    if (later.frame > frame) {
      break;
    }
    auto changes = internal::ReadChangeSet(*later.payload);
    if (!changes.has_value()) {
      return std::unexpected(std::move(changes.error()));
    }
    read.push_back(std::move(*changes));
  }
  std::vector<device::ChangeSet> later;
  later.reserve(read.size());
  for (const internal::ReceivedChangeSet& changes : read) {
    later.push_back(changes.view());
  }
  return stage.HeldAfter(later);
}

// The change sets of `kept`, those kept after the copy of the stage in
// order, of the frames after `from` up to `held`, each read into storage of
// its own, so that they outlive the lock `kept` is read under. Fails when
// one does not read.
template <typename Kept>
std::expected<std::vector<internal::ReceivedChangeSet>, Error> ReadKept(
    const Kept& kept, std::uint32_t from, std::uint32_t held) {
  std::vector<internal::ReceivedChangeSet> read;
  for (const auto& later : kept) {
    if (later.frame <= from || later.frame > held) {
      continue;
    }
    auto changes = internal::ReadChangeSet(*later.payload);
    if (!changes.has_value()) {
      return std::unexpected(std::move(changes.error()));
    }
    read.push_back(std::move(*changes));
  }
  return read;
}

// Adds `figured`, `session`'s figures of a product, to `figures`, folded
// into the last when `last` says they are `session`'s too, a stint of the
// product after the first; `last` becomes `session`.
void AddFigures(std::uint32_t session, device::WorkerFigures figured,
                std::optional<std::uint32_t>& last,
                std::vector<device::WorkerFigures>& figures) {
  if (last == session) {
    AddStint(figured, figures.back());
    return;
  }
  figures.push_back(std::move(figured));
  last = session;
}

// The bytes of `parts`, one after the other, in memory of their own.
std::vector<std::byte> Concatenated(
    std::span<const std::span<const std::byte>> parts) {
  std::size_t size = 0;
  for (const std::span<const std::byte> part : parts) {
    size += part.size();
  }
  // Reserved, so that the bytes of a change set of gigabytes are not copied
  // again as they grow.
  std::vector<std::byte> bytes;
  bytes.reserve(size);
  for (const std::span<const std::byte> part : parts) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  return bytes;
}

// The bytes of `parts`, in memory of their own that whatever sends or keeps
// them shares (Workers::SharedBytes).
std::shared_ptr<const std::vector<std::byte>> Shared(
    std::span<const std::span<const std::byte>> parts) {
  return std::make_shared<const std::vector<std::byte>>(Concatenated(parts));
}

// The change set of `parts` behind a header of its own, `header`, which
// the result views: one kChangeSet message's payload.
std::vector<std::span<const std::byte>> BehindHeader(
    internal::WireWriter& header UMBRA_LIFETIMEBOUND,
    std::span<const std::span<const std::byte>> parts) {
  std::vector<std::span<const std::byte>> all;
  std::ranges::copy(header.parts(), std::back_inserter(all));
  std::ranges::copy(parts, std::back_inserter(all));
  return all;
}

// Whether a number of `numbers` is a key of `within` and not of `without`.
template <typename In, typename Without>
bool IsAnyInWithout(std::span<const std::uint32_t> numbers, const In& within,
                    const Without& without) {
  return std::ranges::any_of(numbers, [&](std::uint32_t number) {
    return within.contains(number) && !without.contains(number);
  });
}

// Writes no float into the film it is given: the copier of a film that
// holds no pass.
std::expected<void, Error> CopyNothing(std::span<float> /*means*/) {
  return {};
}

}  // namespace

// A message for a member's control connection, written: its kind and its
// payload, copied out of the writer, so that it outlives what it was written
// from.
struct Workers::Outgoing {
  // Its kind.
  MessageKind kind = MessageKind::kBlock;
  // Its payload.
  std::vector<std::byte> payload;

  // The message of `kind` that `out` wrote.
  static Outgoing Of(MessageKind kind, internal::WireWriter& out) {
    return {.kind = kind, .payload = Concatenated(out.parts())};
  }
};

struct Workers::QueuedChangeSet {
  // Its frame, and when the member's devices commit it.
  internal::ChangeSetHeader header;
  // Its payload, without the header.
  SharedBytes payload;
};

struct Workers::Receiver {
  // The member; never null.
  Member* member;
  // The header its change set goes out behind.
  internal::ChangeSetHeader header;
  // See Renders.
  Renders renders = Renders::kNo;
  // Its change set's place in the member's queue (Member::queued), once
  // queued.
  std::uint64_t queued = 0;
};

struct Workers::Member {
  // The fields below are set before the member is published in members_,
  // and only read after, from any thread, but the locks.

  // Its session id.
  std::uint32_t session = 0;
  // Its address and port, as the coordinator sees them.
  cluster::Endpoint peer;
  // Its host and devices, from its join.
  std::string host;
  std::vector<std::string> devices;
  // Its connections, open until EndRun; thread-safe themselves.
  std::unique_ptr<cluster::Connection> control;
  std::unique_ptr<cluster::Connection> data;

  // Held while messages go out on its control connection, so that they
  // leave in the order they were recorded in (MemberState::outbox). Taken
  // before mutex_, never after.
  std::mutex send_mutex;

  // Held while its queue changes; taken last, with no other lock taken
  // while it is held.
  std::mutex queue_mutex;
  // Woken as a change set is queued for it, and to stop its sender.
  std::condition_variable_any queue_changed;
  // What is still to go out on its data connection, in order: snapshots,
  // rebuilds and change sets, each behind its header.
  std::deque<QueuedChangeSet> queue UMBRA_GUARDED_BY(queue_mutex);
  // The change sets ever queued for it, counted: the place of the last.
  std::uint64_t queued UMBRA_GUARDED_BY(queue_mutex) = 0;
  // Whether its sender holds a change set it took out of the queue.
  enum class Sending : std::uint8_t {
    // It holds none: it waits for one, or is about to take the next.
    kNo,
    // It holds one: sending it, or just done with it.
    kYes,
  };
  // See Sending; set as the sender takes a change set, cleared as it comes
  // back for the next.
  Sending sending UMBRA_GUARDED_BY(queue_mutex) = Sending::kNo;

  // Read its data connection and its control connection, and send its
  // queue; declared last, so that they are joined before the rest is
  // destroyed.
  std::jthread films;
  std::jthread reader;
  std::jthread sender;

  // Whether something is to go out on its data connection: queued, or held
  // by its sender. Takes queue_mutex, alone.
  [[nodiscard]] Backlog DataBacklog() UMBRA_EXCLUDES(queue_mutex) {
    const std::scoped_lock lock(queue_mutex);
    return !queue.empty() || sending == Sending::kYes ? Backlog::kPending
                                                      : Backlog::kEmpty;
  }

  // What its connections have carried so far.
  [[nodiscard]] LinkCounters Counters() const {
    return CountersOf(*control, *data);
  }

  // Its figures, but those of the phase: its name and its devices.
  [[nodiscard]] device::WorkerFigures Figures() const {
    device::WorkerFigures figures;
    figures.name = host;
    figures.devices = devices;
    return figures;
  }

  // "worker 2 (render02)", for messages.
  [[nodiscard]] std::string Describe() const {
    return std::format("worker {} ({})", session, host);
  }
};

struct Workers::Film {
  // The means, laid out as the product's FilmLayout.
  std::vector<float> means;
  // The passes they average.
  std::uint64_t passes = 0;
  // The worker's render of the product, on its machine.
  std::chrono::nanoseconds work{0};
  // Each of its devices' time rendering the product's batches.
  std::vector<std::chrono::nanoseconds> rendering;
};

struct Workers::Copy {
  // The copy request it answers (internal::FilmRequest::request).
  std::uint64_t request = 0;
  // The passes its means average, as the copies of the worker's devices
  // held them: not the first passes of its blocks.
  device::PassRanges ranges;
  // The means, laid out as the product's FilmLayout; empty when it holds no
  // pass.
  std::vector<float> means;
};

struct Workers::Part {
  // What its connections had carried as it moved to the product.
  LinkCounters start;
  // The passes it has reported taken, counted into the progress.
  std::uint64_t counted = 0;
  // The passes of its film, once Render has taken it in: the first of its
  // blocks, those that reach the merge, and held no more.
  std::uint64_t filmed = 0;
  // The blocks handed to it, in the order sent, which is the order it takes
  // them in: its first `counted` passes are taken, its first `filmed` in
  // its film, and every pass after those may come back.
  std::vector<device::PassBatch> blocks;
  // Its request for a block that it had no pass at hand for, kept until
  // it has one, or may move on.
  std::optional<internal::BlockRequest> kept;
  // Whether it has asked for a block of it: it then sends a film of it,
  // before a leave too.
  enum class Asked : std::uint8_t { kNo, kYes };
  // See Asked.
  Asked asked = Asked::kNo;
  // The last copy request it was asked for its film by; 0 for none.
  std::uint64_t copy_asked = 0;
  // When, by the coordinator's clock, its data connection last carried a
  // byte since it was asked, or it was asked: it answers within kSilence
  // of the request, or carries something towards its answer.
  std::chrono::steady_clock::time_point copy_heard;
  // The bytes its data connection had received by then.
  std::uint64_t copy_bytes = 0;
  // Its last copy of its film; null before the first. Shared with the
  // merge that writes it into Render's film, outside the lock.
  std::shared_ptr<const Copy> copy;

  // The passes of the blocks handed to it.
  [[nodiscard]] std::uint64_t Handed() const {
    std::uint64_t handed = 0;
    for (const device::PassBatch& block : blocks) {
      handed += block.size();
    }
    return handed;
  }
};

struct Workers::Rebuild {
  // The frame it takes the member's devices back to: the copy of the
  // stage's.
  std::uint32_t frame = 0;
  // The frame they hold before it.
  std::uint32_t from = 0;
};

struct Workers::MemberState {
  // What a member does in the run.
  enum class Role : std::uint8_t {
    // Joined before the first commit: it renders from the first commit.
    kReady,
    // It renders the run.
    kRendering,
    // Joined after the first commit: it builds its render data from the
    // snapshot and the change sets after it, and renders once it has
    // committed them all. One that fails stays here, and renders nothing.
    kCatchingUp,
    // It left the run cleanly: it renders nothing more of it, and its
    // connections closing is no failure.
    kLeft,
    // It fell silent for kSilence, or a connection of its failed or closed
    // before it left (include/umbra/remote/liveness.h): it renders nothing
    // more of the run, its connections are closed, and what it still sent
    // is dropped.
    kLost,
  };

  // Whether a connection of its is open.
  enum class Link : std::uint8_t {
    // Open.
    kOpen,
    // Closed, by either end, or failed.
    kClosed,
  };

  // See Role.
  Role role = Role::kReady;
  // Its control connection, as its reader found it.
  Link link = Link::kOpen;
  // Its data connection, as its films' reader found it.
  Link data = Link::kOpen;
  // The change sets of its queue its sender has taken out of it, sent or
  // failed to send, counted: those queued (Member::queued) up to this
  // place are on their way, or will never go.
  std::uint64_t dequeued = 0;
  // The change sets sent to it, the snapshot among them, and those it has
  // answered, counted.
  struct ChangeSets {
    // Sent.
    std::uint64_t sent = 0;
    // Answered: it holds the stage of the last commit once all are.
    std::uint64_t answered = 0;
    // Sent behind its snapshot, to commit as it moves to their frame: it
    // has caught up without them.
    std::uint64_t deferred = 0;
  };

  // See ChangeSets.
  ChangeSets change_sets;
  // The frame of the last change set sent to it; none before the first.
  std::optional<std::uint32_t> latest_frame;
  // The oldest frame it may render: that of the last product sent to it,
  // or of the last change set it commits at once.
  std::uint32_t base_frame = 0;
  // The product it renders: sent to it, and not yet ended for it by an
  // empty block.
  std::optional<std::uint32_t> product;
  // The last product sent to it: it moves only to products after it.
  std::optional<std::uint32_t> last_product;
  // What its connections had carried as the last commit sent it its change
  // set.
  LinkCounters commit_start;
  // Its answer to the change set it answered last.
  std::optional<std::expected<internal::CommittedMessage, Error>> committed;
  // What it said failed, if it did.
  std::optional<std::string> failure;
  // Its part in each open product it moved to, by number.
  std::map<std::uint32_t, Part> parts;
  // The films it sent of open products, by number, until taken in.
  std::map<std::uint32_t, Film> films;
  // The messages recorded for it and not sent yet, in the order recorded:
  // FlushOutboxes sends them outside mutex_, so that no thread that takes
  // mutex_ waits on its socket.
  std::vector<Outgoing> outbox;
  // The rebuild of its render data recorded as it went back to a frame
  // before its devices' and not sent yet: the rebuilding thread sends it,
  // under stage_mutex_, which no thread that holds mutex_ may take.
  std::optional<Rebuild> rebuild;

  // Whether it may render: it renders the run, connected, and not failed.
  [[nodiscard]] bool CanRender() const {
    return role == Role::kRendering && link == Link::kOpen &&
           !failure.has_value();
  }
};

struct Workers::Product {
  // Its number in the run.
  std::uint32_t number = 0;
  // The number of the frame it belongs to.
  std::uint32_t frame_number = 0;
  // How its films are laid out.
  device::FilmLayout layout;
  // Its frame parameters, valid while Render runs; never null.
  const device::FrameParameters* frame;
  // Its counter, by which the render names it; never null.
  const device::PassCounter* passes;
  // Its returned passes, which its counter keeps
  // (device::PassCounter::ContinueWith), so that they outlive the product
  // here, for the coordinator's devices that take from them until they
  // have left it; never null. Their members take a lock of their own, after
  // mutex_ when both are held.
  ReturnedPasses* returns;
  // The passes that workers which left or were lost gave back.
  std::uint64_t returned = 0;
  // The members that moved to it, by session id.
  std::map<std::uint32_t, Member*> members;
  // Whether a member may still move to it.
  enum class Joining : std::uint8_t {
    // It may.
    kOpen,
    // Its end is settled: none moves to it any more.
    kClosed,
  };

  // See Joining.
  Joining joining = Joining::kOpen;
  // The product this is a stint of, under a number of its own: a member's
  // render of it once more after it had passed it, sharing its counter and
  // returned passes; none for a product the render pass opened.
  std::optional<std::uint32_t> stint_of;
  // The numbers of its stints, in the order they began.
  std::vector<std::uint32_t> stints;
  // Of a product the render pass opened, the films its Render has taken
  // in, of it and of its stints, by session id and number, with those that
  // will never come; kept from one of its waits to the next.
  std::map<std::pair<std::uint32_t, std::uint32_t>, TakenFilm> taken;
  // Of a product the render pass opened, its Render's film, which the
  // answers to copy requests go into, valid while Render runs; null for a
  // stint.
  device::HostFilm* UMBRA_NULLABLE film = nullptr;
  // The session ids of the members whose copies, not films, the film
  // holds.
  std::set<std::uint32_t> copied;
};

std::unique_ptr<Workers> Workers::Start(cluster::Listener& listener,
                                        OwnDevices own, Clock clock) {
  auto workers = std::make_unique<Workers>(listener, own, std::move(clock));
  workers->accepting_ =
      std::jthread([raw = workers.get()](const std::stop_token& stop) {
        raw->Accept(stop);
      });
  workers->beating_ =
      std::jthread([raw = workers.get()](const std::stop_token& stop) {
        internal::SendHeartbeats(
            stop, [raw] { return raw->OpenControls(); }, raw->clock_);
      });
  workers->rebuilding_ =
      std::jthread([raw = workers.get()](const std::stop_token& stop) {
        raw->QueueRebuilds(stop);
      });
  return workers;
}

Workers::Workers(cluster::Listener& listener, OwnDevices own, Clock clock)
    : listener_(&listener),
      own_(own),
      clock_(std::move(clock)),
      stage_(std::make_unique<internal::StageCopy>()) {}

Workers::~Workers() {
  rebuilding_.request_stop();
  {
    // Taken and released once the stop is requested, so that the wake
    // cannot fall between the rebuilding thread's look at it and its wait.
    const std::scoped_lock lock(mutex_);
  }
  changed_.notify_all();
  for (std::jthread* thread : {&rebuilding_, &accepting_, &beating_}) {
    thread->request_stop();
    if (thread->joinable()) {
      thread->join();
    }
  }
  EndRun();
}

void Workers::EndRun() {
  std::vector<Member*> members;
  std::vector<Member*> joining;
  {
    const std::scoped_lock lock(mutex_);
    // From here, a member's connections closing is its goodbye.
    run_ = Run::kEnded;
    for (const auto& member : std::views::values(members_)) {
      members.push_back(member.get());
    }
    for (const auto& member : std::views::values(joining_)) {
      joining.push_back(member.get());
    }
  }
  for (const Member* member : members) {
    SendEnd(*member);
  }
  AwaitGoodbyes(members);
  for (Member* member : members) {
    Disconnect(*member);
  }
  for (Member* member : joining) {
    Disconnect(*member);
  }
}

void Workers::SendEnd(const Member& member) {
  if (auto sent = internal::SendEmpty(*member.control, MessageKind::kEnd);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "{}: the end of the run not sent: {}",
                    member.Describe(), sent.error().message());
  }
}

void Workers::AwaitGoodbyes(std::span<Member* const> members) {
  const std::scoped_lock lock(mutex_);
  const auto deadline = std::chrono::steady_clock::now() + kGoodbyeWait;
  for (const Member* member : members) {
    while (StateOf(*member).link == MemberState::Link::kOpen &&
           changed_.wait_until(mutex_, deadline) ==
               std::cv_status::no_timeout) {
    }
  }
}

void Workers::Disconnect(Member& member) {
  member.reader.request_stop();
  member.films.request_stop();
  member.sender.request_stop();
  {
    // Taken and released once the stop is requested, so that the wake
    // cannot fall between the sender's look at it and its wait.
    const std::scoped_lock lock(member.queue_mutex);
  }
  member.queue_changed.notify_all();
  // A send blocked on the data connection returns.
  member.control->Close();
  member.data->Close();
  for (std::jthread* thread : {&member.reader, &member.films, &member.sender}) {
    if (thread->joinable()) {
      thread->join();
    }
  }
}

void Workers::Accept(const std::stop_token& stop) {
  core::ConfigureThread("accept");
  while (!stop.stop_requested()) {
    auto accepted = listener_->Accept(kPoll);
    if (!accepted.has_value()) {
      UMBRA_LOG_ERROR(kCluster, "no more workers can connect: {}",
                      accepted.error().message());
      return;
    }
    if (!accepted->has_value()) {
      continue;
    }
    cluster::Link& link = **accepted;
    auto member = std::make_unique<Member>();
    member->session = link.session;
    member->peer = link.peer;
    member->control = std::move(link.control);
    member->data = std::move(link.data);
    Member& joining = *member;
    const std::scoped_lock lock(mutex_);
    joining_.emplace(joining.session, std::move(member));
    ++awaited_joins_;
    joining.films = std::jthread([this, &joining](const std::stop_token& end) {
      ReadFilms(joining, end);
    });
    joining.reader = std::jthread(
        [this, &joining](const std::stop_token& end) { Serve(joining, end); });
    joining.sender = std::jthread([this, &joining](const std::stop_token& end) {
      SendQueued(joining, end);
    });
  }
}

void Workers::Serve(Member& member, const std::stop_token& stop) {
  core::ConfigureThread("read");
  auto join = AwaitJoin(*member.control, stop);
  if (!join.has_value()) {
    {
      const std::scoped_lock lock(mutex_);
      --awaited_joins_;
    }
    changed_.notify_all();
    UMBRA_LOG_WARNING(kCluster, "the peer at {} refused as a worker: {}",
                      cluster::FormatEndpoint(member.peer),
                      join.error().message());
    member.control->Close();
    member.data->Close();
    return;
  }
  // Its silence counts from its join, whatever its admission takes.
  SilenceWatch silence(clock_);
  // Written before Admit publishes the member, read-only after.
  member.host = std::move(join->host);
  member.devices = std::move(join->devices);
  Admit(member);
  Read(member, silence);
}

void Workers::Admit(Member& member) {
  {
    const std::scoped_lock lock(mutex_);
    // Once the first commit has gone out, the run never goes back to
    // before it: AdmitLate need not look again.
    if (run_ == Run::kBeforeFirstCommit) {
      states_.emplace(member.session, std::make_unique<MemberState>());
      members_.insert(joining_.extract(member.session));
      --awaited_joins_;
      changed_.notify_all();
      UMBRA_LOG_INFO(kCluster, "{} joined from {}, with {}", member.Describe(),
                     cluster::FormatEndpoint(member.peer),
                     Listed(member.devices));
      return;
    }
  }
  AdmitLate(member);
}

void Workers::AdmitLate(Member& member) {
  // Under the stage lock, no commit runs: the snapshot holds the last, and
  // the next commit, which counts the member as catching up, queues its
  // change set after the snapshot.
  const std::scoped_lock stage_lock(stage_mutex_);
  AdvanceStage();
  {
    const std::scoped_lock lock(mutex_);
    auto state = std::make_unique<MemberState>();
    state->role = MemberState::Role::kCatchingUp;
    state->change_sets.sent = 1 + kept_.size();
    state->change_sets.deferred = kept_.size();
    state->latest_frame = frames_ - 1;
    state->base_frame = stage_frame_;
    states_.emplace(member.session, std::move(state));
    members_.insert(joining_.extract(member.session));
    --awaited_joins_;
  }
  changed_.notify_all();
  UMBRA_LOG_INFO(kCluster,
                 "{} joined from {}, with {}, while the run renders: it "
                 "catches up from a snapshot of the stage of frame {}",
                 member.Describe(), cluster::FormatEndpoint(member.peer),
                 Listed(member.devices), stage_frame_);
  QueueSnapshot(member, stage_frame_);
}

void Workers::QueueSnapshot(Member& member, std::uint32_t frame) {
  // Taken under the stage lock: the first change set's bytes, shared, while
  // the copy holds only them, or else bytes of its own, one more copy of the
  // stage for as long as the send lasts, so that no commit waits for it.
  Queue(member, {.frame = frame, .commit = internal::CommitWhen::kAtOnce},
        stage_->Snapshot());
  QueueKept(member);
}

void Workers::QueueKept(Member& member) {
  for (const KeptChangeSet& kept : kept_) {
    Queue(member,
          {.frame = kept.frame, .commit = internal::CommitWhen::kWithItsFrame},
          kept.payload);
  }
}

std::uint64_t Workers::Queue(Member& member,
                             const internal::ChangeSetHeader& header,
                             SharedBytes payload) {
  std::uint64_t place = 0;
  {
    const std::scoped_lock lock(member.queue_mutex);
    member.queue.push_back({.header = header, .payload = std::move(payload)});
    place = ++member.queued;
  }
  member.queue_changed.notify_all();
  return place;
}

std::optional<Workers::QueuedChangeSet> Workers::TakeQueued(
    Member& member, const std::stop_token& stop) {
  const std::scoped_lock lock(member.queue_mutex);
  member.sending = Member::Sending::kNo;
  while (!stop.stop_requested() && member.queue.empty()) {
    member.queue_changed.wait(member.queue_mutex);
  }
  if (stop.stop_requested()) {
    return std::nullopt;
  }
  QueuedChangeSet next = std::move(member.queue.front());
  member.queue.pop_front();
  member.sending = Member::Sending::kYes;
  return next;
}

void Workers::SendQueued(Member& member, const std::stop_token& stop) {
  core::ConfigureThread("send-changes");
  while (std::optional<QueuedChangeSet> next = TakeQueued(member, stop)) {
    internal::WireWriter header;
    internal::WriteChangeSetHeader(next->header, header);
    const std::array<std::span<const std::byte>, 1> payload = {*next->payload};
    // Blocks for as long as the member reads nothing, until its connections
    // close: its reader holds it failed once nothing of it has left for
    // kSilence (Read).
    const auto sent = member.data->SendParts(MessageKind::kChangeSet,
                                             BehindHeader(header, payload));
    // Once a send fails, nothing more goes out: the rest of the queue is
    // dropped, so that a member lost holds no change set.
    const std::uint64_t dropped = sent.has_value() ? 0 : DropQueue(member);
    {
      const std::scoped_lock lock(mutex_);
      StateOf(member).dequeued += 1 + dropped;
    }
    changed_.notify_all();
    if (!sent.has_value()) {
      Lose(member,
           std::format("a change set not sent: {}", sent.error().message()));
    }
  }
}

std::uint64_t Workers::DropQueue(Member& member) {
  const std::scoped_lock lock(member.queue_mutex);
  const std::uint64_t dropped = member.queue.size();
  member.queue.clear();
  return dropped;
}

void Workers::AwaitRebuild(const std::stop_token& stop) {
  const std::scoped_lock lock(mutex_);
  while (!stop.stop_requested() && !HasRebuildToSend()) {
    changed_.wait(mutex_);
  }
}

void Workers::QueueRebuilds(const std::stop_token& stop) {
  core::ConfigureThread("rebuilds");
  while (true) {
    AwaitRebuild(stop);
    if (stop.stop_requested()) {
      return;
    }
    // The rebuild is written and queued under the stage lock, as a snapshot
    // is: the copy it is written from holds still, and no commit queues a
    // change set between it and the change sets kept after it.
    const std::scoped_lock stage_lock(stage_mutex_);
    AdvanceStage();
    Rebuild rebuild;
    if (Member* const UMBRA_NULLABLE member =
            TakeRebuild(rebuild, 1 + kept_.size());
        member != nullptr) {
      QueueRebuild(*member, rebuild);
    }
  }
}

bool Workers::HasRebuildToSend() const {
  return std::ranges::any_of(std::views::values(states_),
                             [](const std::unique_ptr<MemberState>& state) {
                               return state->rebuild.has_value() &&
                                      state->link == MemberState::Link::kOpen;
                             });
}

Workers::Member* UMBRA_NULLABLE Workers::TakeRebuild(Rebuild& rebuild,
                                                     std::size_t change_sets) {
  const std::scoped_lock lock(mutex_);
  for (const auto& [session, member] : members_) {
    MemberState& state = *states_.at(session);
    if (!state.rebuild.has_value()) {
      continue;
    }
    const Rebuild taken = *state.rebuild;
    state.rebuild.reset();
    if (state.link != MemberState::Link::kOpen) {
      continue;
    }
    rebuild = taken;
    state.change_sets.sent += change_sets;
    return member.get();
  }
  return nullptr;
}

void Workers::QueueRebuild(Member& member, const Rebuild& rebuild) {
  // A member goes back only to the frame the copy holds; the copy moves on
  // only once no product of that frame is in progress, the one it went back
  // to among them.
  if (stage_frame_ != rebuild.frame) {
    Fail(member, std::format("its render data could not be rebuilt to frame "
                             "{}: the copy of the stage holds frame {}",
                             rebuild.frame, stage_frame_));
    return;
  }
  const auto held = HeldAfter(*stage_, kept_, rebuild.from);
  if (!held.has_value()) {
    Fail(member, std::format("a change set kept does not read: {}",
                             held.error().message()));
    return;
  }
  // To commit at once: the member renders nothing as it arrives, and the
  // product it went back to waits for it. Written into bytes of its own,
  // as a snapshot is.
  internal::WireWriter body;
  stage_->WriteRebuild(*held, body);
  Queue(member,
        {.frame = rebuild.frame, .commit = internal::CommitWhen::kAtOnce},
        Shared(body.parts()));
  QueueKept(member);
  UMBRA_LOG_DEBUG(kCluster, "{}: its render data rebuilt from frame {} to {}",
                  member.Describe(), rebuild.from, rebuild.frame);
}

void Workers::AdvanceStage() {
  std::uint32_t oldest = 0;
  {
    const std::scoped_lock lock(mutex_);
    oldest = OldestFrameInProgress();
  }
  while (!kept_.empty() && kept_.front().frame <= oldest) {
    // The copy takes the bytes the queues share, and holds them, or the
    // prims read from them, as the one copy of the change set.
    stage_->Apply(kept_.front().payload);
    stage_frame_ = kept_.front().frame;
    kept_.pop_front();
  }
  const std::scoped_lock lock(mutex_);
  staged_frame_ = stage_frame_;
}

std::uint32_t Workers::OldestFrameInProgress() const {
  // Products of the frame AwaitRoomFor is on may still come.
  std::uint32_t oldest = std::min(frames_ - 1, opening_frame_);
  for (const std::unique_ptr<Product>& product :
       std::views::values(products_)) {
    oldest = std::min(oldest, product->frame_number);
  }
  for (const Reservation& reservation : std::views::values(reserved_)) {
    oldest = std::min(oldest, reservation.frame);
  }
  for (const std::uint32_t frame : std::views::values(rewound_)) {
    oldest = std::min(oldest, frame);
  }
  return oldest;
}

std::vector<cluster::Connection*> Workers::OpenControls() const {
  const std::scoped_lock lock(mutex_);
  std::vector<cluster::Connection*> controls;
  for (const auto& [session, member] : members_) {
    if (states_.at(session)->link == MemberState::Link::kOpen) {
      controls.push_back(member->control.get());
    }
  }
  return controls;
}

Workers::MemberState& Workers::StateOf(const Member& member) {
  return *states_.at(member.session);
}

std::size_t Workers::OpenMembers() const {
  return static_cast<std::size_t>(
      std::ranges::count_if(std::views::values(states_),
                            [](const std::unique_ptr<MemberState>& state) {
                              return state->link == MemberState::Link::kOpen &&
                                     state->role != MemberState::Role::kLeft &&
                                     !state->failure.has_value();
                            }));
}

void Workers::Read(Member& member, SilenceWatch& silence) {
  ProgressWatch progress(clock_);
  while (true) {
    const auto received = member.control->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      EndReading(member, received);
      return;
    }
    // What is to go out is looked at before what has gone, so that a send
    // that ends between the two looks shows as progress.
    const Backlog backlog = member.DataBacklog();
    progress.Look(backlog, member.data->figures().sent_bytes);
    if (progress.IsLong()) {
      Lose(member, std::format("it stopped reading: nothing went out on its "
                               "data connection for {}",
                               core::FormatDuration(kSilence)));
      return;
    }
    if (received->status == cluster::ReceiveStatus::kMessage) {
      silence.Heard();
      Handle(member, *received);
    } else if (silence.IsLong()) {
      // Judged only once nothing is waiting: see liveness.h.
      Lose(member, std::format("it sent nothing for {}",
                               core::FormatDuration(kSilence)));
      return;
    }
  }
}

void Workers::EndReading(
    const Member& member,
    const std::expected<cluster::Received, Error>& received) {
  UMBRA_LOG_DEBUG(kCluster, "{}: its connections closed{}", member.Describe(),
                  received.has_value()
                      ? std::string()
                      : std::format(": {}", received.error().message()));
  // Before the link is marked closed, so that no wait sees it closed and
  // not yet lost.
  Lose(member, "its connections closed before it left the run");
  {
    const std::scoped_lock lock(mutex_);
    StateOf(member).link = MemberState::Link::kClosed;
  }
  changed_.notify_all();
}

void Workers::ReadFilms(Member& member, const std::stop_token& stop) {
  core::ConfigureThread("read-films");
  while (!stop.stop_requested()) {
    const auto received = member.data->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      EndOfData(member);
      return;
    }
    if (received->status == cluster::ReceiveStatus::kTimedOut) {
      continue;
    }
    if (received->kind == MessageKind::kFilmCopy) {
      ReadCopy(member, received->payload);
      continue;
    }
    if (received->kind != MessageKind::kFilm) {
      Fail(member, std::format("it sent a {} message on its data connection",
                               cluster::MessageKindName(received->kind)));
      continue;
    }
    const auto film = internal::ReadFilm(received->payload);
    if (!film.has_value()) {
      Fail(member, std::string(film.error().message()));
      continue;
    }
    KeepFilm(member, *film);
  }
}

void Workers::KeepFilm(const Member& member,
                       const internal::FilmMessage& film) {
  // Copied before the lock is taken: it may be large.
  Film kept{
      .means = std::vector<float>(static_cast<std::size_t>(film.header.floats)),
      .passes = film.header.passes,
      .work = film.header.work,
      .rendering = film.header.rendering,
  };
  std::ranges::copy(film.means,
                    std::as_writable_bytes(std::span(kept.means)).begin());
  {
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    // A film of a member lost, or of a product closed, is dropped: its
    // passes have gone back, or the product has ended without it.
    if (state.role == MemberState::Role::kLost ||
        !products_.contains(film.header.product)) {
      return;
    }
    state.films.insert_or_assign(film.header.product, std::move(kept));
  }
  changed_.notify_all();
}

void Workers::ReadCopy(const Member& member,
                       std::span<const std::byte> payload) {
  const auto copy = internal::ReadFilmCopy(payload);
  if (!copy.has_value()) {
    Fail(member, std::string(copy.error().message()));
    return;
  }
  KeepCopy(member, *copy);
}

void Workers::KeepCopy(const Member& member,
                       const internal::FilmCopyMessage& copy) {
  // Copied before the lock is taken: it may be large.
  auto kept = std::make_shared<Copy>();
  kept->request = copy.header.request;
  for (const device::PassBatch& range : copy.header.ranges) {
    if (range.first >= range.end) {
      Fail(member, "it sent a copy of its film with an empty range of passes");
      return;
    }
    kept->ranges.Add(range);
  }
  kept->means.resize(static_cast<std::size_t>(copy.header.floats));
  std::ranges::copy(copy.means,
                    std::as_writable_bytes(std::span(kept->means)).begin());
  std::optional<std::string> wrong;
  {
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    const Product* const UMBRA_NULLABLE product = Find(copy.header.product);
    const auto part = state.parts.find(copy.header.product);
    // A copy of a member lost, of a product closed, or once the film it
    // copies is in, which holds every pass the copy holds, is dropped.
    if (state.role == MemberState::Role::kLost || product == nullptr ||
        part == state.parts.end() ||
        state.films.contains(copy.header.product)) {
      return;
    }
    wrong = CheckCopy(*kept, product->layout, part->second);
    if (!wrong.has_value()) {
      part->second.copy = std::move(kept);
    }
  }
  if (wrong.has_value()) {
    Fail(member, *std::move(wrong));
    return;
  }
  changed_.notify_all();
}

std::optional<std::string> Workers::CheckCopy(const Copy& copy,
                                              const device::FilmLayout& layout,
                                              const Part& part) {
  if (copy.ranges.passes() > 0 && copy.means.size() != layout.floats) {
    return std::format(
        "its copy of its film holds {} floats, not the "
        "product's {}",
        copy.means.size(), layout.floats);
  }
  // A pass not handed to it would reach a checkpoint twice, or without
  // being rendered.
  device::PassRanges handed;
  for (const device::PassBatch& block : part.blocks) {
    handed.Add(block);
  }
  const bool within = std::ranges::all_of(
      copy.ranges.ranges(), [&handed](const device::PassBatch& range) {
        return std::ranges::any_of(
            handed.ranges(), [&range](const device::PassBatch& block) {
              return block.first <= range.first && range.end <= block.end;
            });
      });
  if (!within) {
    return std::string("its copy of its film holds passes not handed to it");
  }
  return std::nullopt;
}

void Workers::EndOfData(const Member& member) {
  {
    const std::scoped_lock lock(mutex_);
    // A peer refused before its join has no state.
    if (!states_.contains(member.session)) {
      return;
    }
  }
  // A worker sends its films before its leave, and closes only once the
  // leave is answered, after its films are in: so one that left and closed
  // owes no film. One that did not leave has failed.
  if (!HasLeft(member)) {
    Lose(member, "its data connection closed before it left the run");
  }
  {
    const std::scoped_lock lock(mutex_);
    StateOf(member).data = MemberState::Link::kClosed;
  }
  changed_.notify_all();
}

void Workers::Lose(const Member& member, std::string_view why) {
  std::uint64_t returned = 0;
  {
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    // One that left, or closes as the run ends, is no failure; one that
    // reported a failure fails the render already.
    if (run_ == Run::kEnded || state.role == MemberState::Role::kLeft ||
        state.role == MemberState::Role::kLost || state.failure.has_value()) {
      return;
    }
    if (state.role == MemberState::Role::kRendering) {
      returned = ReturnLost(member, state);
    }
    state.role = MemberState::Role::kLost;
    state.link = MemberState::Link::kClosed;
    state.product.reset();
    state.outbox.clear();
    Reassign();
  }
  changed_.notify_all();
  // Its readers find its connections closed: nothing more of it is taken
  // in.
  member.control->Close();
  member.data->Close();
  FlushOutboxes();
  WarnLost(member, why, returned);
}

void Workers::WarnLost(const Member& member, std::string_view why,
                       std::uint64_t returned) {
  UMBRA_LOG_WARNING(kCluster,
                    "{} failed: {}; it renders nothing more of the "
                    "run{}",
                    member.Describe(), why,
                    returned > 0
                        ? std::format(", and {} passes of its products go to "
                                      "the others",
                                      core::FormatCount(returned))
                        : std::string());
}

std::uint64_t Workers::ReturnLost(const Member& member, MemberState& state) {
  std::uint64_t returned = 0;
  for (auto& [number, part] : state.parts) {
    const auto product = products_.find(number);
    if (product == products_.end() ||
        !product->second->members.contains(member.session)) {
      continue;
    }
    part.kept.reset();
    DropCopyOf(member.session, number);
    const std::uint64_t part_returned =
        ReturnLost(part, *product->second->returns);
    product->second->returned += part_returned;
    returned += part_returned;
  }
  return returned;
}

std::uint64_t Workers::ReturnLost(Part& part, ReturnedPasses& returns) {
  // Its blocks, in the order sent: the first `filmed` passes are in its
  // film, merged, and every pass after them is still held, in no film taken
  // in, so it returns as a leave's do. Those it reported taken are taken
  // off the progress first, which counts them again as they render again.
  if (part.counted > part.filmed) {
    returns.Uncount(part.counted - part.filmed);
    part.counted = part.filmed;
  }
  std::uint64_t returned = 0;
  std::uint64_t start = 0;
  for (device::PassBatch& block : part.blocks) {
    const std::uint64_t end = start + block.size();
    const device::PassBatch held = Slice(block, start, part.filmed, end);
    returns.Return(held);
    returned += held.size();
    // What is left of the block is what its film holds of it.
    block = Slice(block, start, 0, part.filmed);
    start = end;
  }
  std::erase_if(part.blocks,
                [](const device::PassBatch& block) { return block.IsEmpty(); });
  return returned;
}

void Workers::Handle(Member& member, const cluster::Received& received) {
  switch (received.kind) {
    case MessageKind::kHeartbeat:
      return;
    case MessageKind::kBlockRequest:
      AnswerRequest(member, received.payload);
      return;
    case MessageKind::kLeave:
      Leave(member, received.payload);
      return;
    case MessageKind::kCommitted:
      RecordCommitted(member, internal::ReadCommitted(received.payload));
      return;
    case MessageKind::kFailure: {
      auto failure = internal::ReadFailure(received.payload);
      Fail(member, failure.has_value()
                       ? std::move(*failure)
                       : std::string(failure.error().message()));
      return;
    }
    default:
      Fail(member, std::format("it sent a {} message on its control "
                               "connection",
                               cluster::MessageKindName(received.kind)));
      return;
  }
}

void Workers::RecordCommitted(
    Member& member,
    std::expected<internal::CommittedMessage, Error> committed) {
  CaughtUp caught_up = CaughtUp::kNo;
  std::string failure;
  std::uint32_t frame = 0;
  {
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    state.committed = std::move(committed);
    ++state.change_sets.answered;
    caught_up = CatchUp(state);
    if (caught_up == CaughtUp::kFailed && state.failure.has_value()) {
      failure = *state.failure;
    }
    if (caught_up == CaughtUp::kYes) {
      frame = state.base_frame;
      Reassign();
    }
  }
  changed_.notify_all();
  if (caught_up == CaughtUp::kFailed) {
    UMBRA_LOG_WARNING(kCluster, "{}: {}; it renders nothing of this run",
                      member.Describe(), failure);
    return;
  }
  if (caught_up == CaughtUp::kYes) {
    UMBRA_LOG_INFO(kCluster, "{} has caught up: it renders from frame {} on",
                   member.Describe(), frame);
    FlushOutboxes();
  }
}

Workers::CaughtUp Workers::CatchUp(MemberState& state) {
  if (state.role != MemberState::Role::kCatchingUp ||
      state.failure.has_value() || !state.committed.has_value()) {
    return CaughtUp::kNo;
  }
  // A change set it failed, or whose answer was unreadable, leaves it with
  // render data it cannot render from: it fails, and nothing waits for it.
  if (!state.committed->has_value()) {
    state.failure = std::string(state.committed->error().message());
    return CaughtUp::kFailed;
  }
  if (state.change_sets.answered + state.change_sets.deferred !=
      state.change_sets.sent) {
    return CaughtUp::kNo;
  }
  // It holds the frame of its snapshot, or of the last change set it
  // committed at once: it moves to the products of that frame and after,
  // committing those it holds as it moves.
  state.role = MemberState::Role::kRendering;
  return CaughtUp::kYes;
}

void Workers::Fail(const Member& member, std::string failure) {
  bool catching_up = false;
  {
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    catching_up = state.role == MemberState::Role::kCatchingUp;
    state.failure = failure;
  }
  changed_.notify_all();
  if (catching_up) {
    UMBRA_LOG_WARNING(kCluster, "{}: {}; it renders nothing of this run",
                      member.Describe(), failure);
  }
}

void Workers::AnswerRequest(const Member& member,
                            std::span<const std::byte> payload) {
  const auto request = internal::ReadBlockRequest(payload);
  if (!request.has_value()) {
    Fail(member, std::string(request.error().message()));
    return;
  }
  {
    const std::scoped_lock lock(mutex_);
    if (const std::optional<device::PassBatch> block =
            HandBlock(member, *request);
        block.has_value()) {
      internal::WireWriter out;
      internal::WriteBlock({.product = request->product, .block = *block}, out);
      StateOf(member).outbox.push_back(Outgoing::Of(MessageKind::kBlock, out));
    }
    Reassign();
  }
  // The passes counted, or the blocks taken, may have spent the counter,
  // and a count of more passes than were handed out fails the member.
  changed_.notify_all();
  FlushOutboxes();
}

std::optional<device::PassBatch> Workers::HandBlock(
    const Member& member, const internal::BlockRequest& request) {
  MemberState& state = StateOf(member);
  Product* const UMBRA_NULLABLE product = Find(request.product);
  if (product == nullptr || !product->members.contains(member.session) ||
      !state.CanRender() || state.product != request.product) {
    return device::PassBatch{.first = 0, .end = 0};
  }
  Part& part = state.parts[request.product];
  part.asked = Part::Asked::kYes;
  CountTaken(state, part, *product->returns, request.taken);
  // A request replaces the one kept, if any: the worker asks again when it
  // holds nothing, and one answer serves both.
  part.kept.reset();
  std::optional<device::PassBatch> block =
      TakeFor(state, part, *product, request.wanted);
  if (!block.has_value()) {
    part.kept = request;
  } else if (block->IsEmpty()) {
    state.product.reset();
  }
  return block;
}

std::optional<device::PassBatch> Workers::TakeFor(MemberState& state,
                                                  Part& part,
                                                  const Product& product,
                                                  std::uint32_t wanted) {
  ReturnedPasses& returned = *product.returns;
  // A block is a batch of the counter, of the size the worker asks for,
  // or the first passes of a returned range (include/umbra/remote/blocks.h).
  const device::PassBatch block = returned.TakeBlock(std::max(wanted, 1U));
  if (!block.IsEmpty()) {
    part.blocks.push_back(block);
    return block;
  }
  // Every pass reported taken, none comes back but through a worker's
  // failure, and the worker's film, which only an empty block lets it
  // send, is what holds its passes no more. With none at hand, the worker
  // moves on when a later product has passes for it, or goes back to an
  // earlier one no other worker would render; it waits for a block to come
  // back otherwise.
  const std::uint32_t number = product.stint_of.value_or(product.number);
  if (returned.IsAllReported() || HasPlaceAfter(state, number) ||
      PlaceBehind(state, number) != nullptr) {
    return block;
  }
  return std::nullopt;
}

void Workers::CountTaken(MemberState& state, Part& part,
                         ReturnedPasses& returns, std::uint64_t taken) {
  // A worker that says it took more than it was handed is wrong, and the
  // counter, which only counts passes it holds, must not believe it.
  if (taken > part.Handed()) {
    state.failure = std::format(
        "it says it took {} passes of the product, of {} handed to it", taken,
        part.Handed());
    return;
  }
  // The passes its devices have taken count into the progress as they are
  // reported, each once, and stay held until its film is taken in.
  if (taken > part.counted) {
    returns.Count(taken - part.counted);
    part.counted = taken;
  }
}

Workers::Product* UMBRA_NULLABLE Workers::Find(std::uint32_t number) const {
  const auto found = products_.find(number);
  return found == products_.end() ? nullptr : found->second.get();
}

bool Workers::CanMoveTo(const MemberState& state, const Product& product) {
  return state.latest_frame.has_value() &&
         product.frame_number >= state.base_frame &&
         product.frame_number <= *state.latest_frame &&
         (!state.last_product.has_value() ||
          product.number > *state.last_product) &&
         product.joining == Product::Joining::kOpen;
}

bool Workers::HasPlaceAfter(const MemberState& state,
                            std::uint32_t number) const {
  for (const auto& [later, product] : products_) {
    if (later > number && CanMoveTo(state, *product) &&
        product->returns->HasPassAtHand()) {
      return true;
    }
  }
  return false;
}

bool Workers::CanGoBackTo(const MemberState& state,
                          const Product& product) const {
  // With devices of its own, the coordinator's devices come back for the
  // passes returned to a product that no worker is on, rebuilding their
  // render data to its frame when they hold a later one: no worker goes
  // back for them.
  if (own_ != OwnDevices::kNone || product.stint_of.has_value() ||
      product.joining != Product::Joining::kOpen || !state.CanRender() ||
      !state.latest_frame.has_value() ||
      product.frame_number > *state.latest_frame || CanMoveTo(state, product)) {
    return false;
  }
  // Its devices hold the product's frame, or will as they move to it, or
  // rebuild their render data to it from the copy of the stage.
  return product.frame_number >= state.base_frame ||
         product.frame_number == staged_frame_;
}

bool Workers::IsOn(const MemberState& state, const Product& product) {
  return state.product.has_value() &&
         (*state.product == product.number ||
          std::ranges::contains(product.stints, *state.product));
}

bool Workers::HasOtherFor(const MemberState& state,
                          const Product& product) const {
  return std::ranges::any_of(
      std::views::values(states_),
      [&](const std::unique_ptr<MemberState>& other) {
        return other.get() != &state &&
               (other->CanRender() ||
                (other->role == MemberState::Role::kCatchingUp &&
                 other->link == MemberState::Link::kOpen &&
                 !other->failure.has_value())) &&
               (IsOn(*other, product) || CanMoveTo(*other, product));
      });
}

Workers::Product* UMBRA_NULLABLE Workers::PlaceBehind(
    const MemberState& state, std::optional<std::uint32_t> number) const {
  for (const auto& [earlier, product] : products_) {
    if (earlier != number && CanGoBackTo(state, *product) &&
        product->returns->HasPassAtHand() && !HasOtherFor(state, *product)) {
      return product.get();
    }
  }
  return nullptr;
}

void Workers::GoBack(Member& member, MemberState& state, Product& product) {
  const std::uint32_t stint = next_product_++;
  products_.emplace(stint, std::make_unique<Product>(Product{
                               .number = stint,
                               .frame_number = product.frame_number,
                               .layout = product.layout,
                               .frame = product.frame,
                               .passes = product.passes,
                               .returns = product.returns,
                               .returned = 0,
                               .members = {{member.session, &member}},
                               // Only this member renders it.
                               .joining = Product::Joining::kClosed,
                               .stint_of = product.number,
                               .stints = {},
                               .taken = {},
                               .film = nullptr,
                               .copied = {},
                           }));
  product.stints.push_back(stint);
  if (product.frame_number < state.base_frame) {
    state.rebuild =
        Rebuild{.frame = product.frame_number, .from = state.base_frame};
  }
  // Its last product stays: it moves on to the products after it.
  state.product = stint;
  state.base_frame = product.frame_number;
  Part part;
  part.start = member.Counters();
  state.parts.insert_or_assign(stint, std::move(part));
  internal::WireWriter out;
  internal::WriteProduct(stint, product.frame_number, *product.frame, out);
  state.outbox.push_back(Outgoing::Of(MessageKind::kProduct, out));
  UMBRA_LOG_DEBUG(kCluster,
                  "worker {} goes back to product {} of frame {}, as {}",
                  member.session, product.number, product.frame_number, stint);
}

void Workers::Reassign() {
  for (const auto& [session, member] : members_) {
    MemberState& state = *states_.at(session);
    if (!state.CanRender()) {
      continue;
    }
    if (state.product.has_value()) {
      AnswerKept(state, *state.product);
    }
    if (!state.product.has_value()) {
      MoveOn(*member, state);
    }
  }
}

void Workers::AnswerKept(MemberState& state, std::uint32_t number) {
  Part& part = state.parts[number];
  if (!part.kept.has_value()) {
    return;
  }
  const Product* const UMBRA_NULLABLE product = Find(number);
  // Its product closed: the request gets an empty block.
  const std::optional<device::PassBatch> block =
      product != nullptr ? TakeFor(state, part, *product, part.kept->wanted)
                         : std::optional<device::PassBatch>(
                               device::PassBatch{.first = 0, .end = 0});
  if (!block.has_value()) {
    return;
  }
  part.kept.reset();
  internal::WireWriter out;
  internal::WriteBlock({.product = number, .block = *block}, out);
  state.outbox.push_back(Outgoing::Of(MessageKind::kBlock, out));
  if (block->IsEmpty()) {
    state.product.reset();
  }
}

void Workers::MoveOn(Member& member, MemberState& state) {
  for (const auto& [number, product] : products_) {
    // The oldest product first: one it may go back to, with a pass at hand
    // no other member would take, before the later ones.
    if (CanGoBackTo(state, *product) && product->returns->HasPassAtHand() &&
        !HasOtherFor(state, *product)) {
      GoBack(member, state, *product);
      return;
    }
    if (!CanMoveTo(state, *product) || !product->returns->HasPassAtHand()) {
      continue;
    }
    product->members.emplace(member.session, &member);
    state.product = number;
    state.last_product = number;
    state.base_frame = product->frame_number;
    Part part;
    part.start = member.Counters();
    state.parts.insert_or_assign(number, std::move(part));
    // Written under the lock: the frame parameters are valid while the
    // product is open.
    internal::WireWriter out;
    internal::WriteProduct(number, product->frame_number, *product->frame, out);
    state.outbox.push_back(Outgoing::Of(MessageKind::kProduct, out));
    return;
  }
}

void Workers::FlushOutboxes() {
  for (Member* member : WithMessagesToSend()) {
    Flush(*member);
  }
}

std::vector<Workers::Member*> Workers::WithMessagesToSend() {
  const std::scoped_lock lock(mutex_);
  std::vector<Member*> pending;
  for (const auto& [session, member] : members_) {
    if (!states_.at(session)->outbox.empty()) {
      pending.push_back(member.get());
    }
  }
  return pending;
}

void Workers::Flush(Member& member) {
  // Whoever records a message flushes after: the first to take send_mutex
  // sends every message recorded so far, in order, and the others find
  // nothing left, or the messages recorded after.
  const std::scoped_lock sending(member.send_mutex);
  std::vector<Outgoing> messages;
  {
    const std::scoped_lock lock(mutex_);
    messages.swap(StateOf(member).outbox);
  }
  for (const Outgoing& message : messages) {
    if (auto sent = member.control->Send(message.kind, message.payload);
        !sent.has_value()) {
      // Its reader finds its connections closed.
      UMBRA_LOG_DEBUG(kCluster, "{}: a {} message not sent: {}",
                      member.Describe(), cluster::MessageKindName(message.kind),
                      sent.error().message());
    }
  }
}

void Workers::Leave(Member& member, std::span<const std::byte> payload) {
  const auto leave = internal::ReadLeave(payload);
  if (!leave.has_value()) {
    Fail(member, std::string(leave.error().message()));
    return;
  }
  std::uint64_t returned = 0;
  std::vector<std::uint32_t> due;
  {
    const std::scoped_lock lock(mutex_);
    // A leave read before the member was lost, and handled after, changes
    // nothing: its passes went back with the loss, and the film it sent before
    // its leave would merge them twice (TakeFilms). Its connections are
    // closed: no answer can reach it.
    if (StateOf(member).role == MemberState::Role::kLost) {
      return;
    }
    returned = RecordLeave(member, *leave);
    due = FilmsDue(StateOf(member));
    Reassign();
  }
  changed_.notify_all();
  FlushOutboxes();
  UMBRA_LOG_INFO(kCluster, "{} left the run{}", member.Describe(),
                 returned > 0 ? std::format(", returning {} passes",
                                            core::FormatCount(returned))
                              : std::string());
  // The answer lets it close. A connection closed with bytes unread on
  // its end resets, and a reset drops what the coordinator has not read
  // yet: so the answer goes only once the films it sent before the leave
  // are in. What the reset may then drop, the coordinator no longer needs.
  AwaitFilms(member, due);
  SendEnd(member);
}

std::vector<std::uint32_t> Workers::FilmsDue(const MemberState& state) const {
  // It sends a film of every product it asked blocks of, before its leave.
  std::vector<std::uint32_t> due;
  for (const auto& [number, part] : state.parts) {
    if (part.asked == Part::Asked::kYes && products_.contains(number) &&
        !state.films.contains(number)) {
      due.push_back(number);
    }
  }
  return due;
}

void Workers::AwaitFilms(const Member& member,
                         std::span<const std::uint32_t> due) {
  const std::scoped_lock lock(mutex_);
  const MemberState& state = StateOf(member);
  // A member that reported a failure sends no film of the product it
  // failed.
  while (state.data == MemberState::Link::kOpen &&
         state.role != MemberState::Role::kLost && !state.failure.has_value() &&
         IsAnyFilmDue(state, due)) {
    changed_.wait(mutex_);
  }
}

bool Workers::IsAnyFilmDue(const MemberState& state,
                           std::span<const std::uint32_t> due) const {
  // A product that has ended has taken the film in, and forgotten it, or
  // ended without it.
  return IsAnyInWithout(due, products_, state.films);
}

std::uint64_t Workers::RecordLeave(const Member& member,
                                   const internal::LeaveMessage& leave) {
  MemberState& state = StateOf(member);
  Product* const UMBRA_NULLABLE product = Find(leave.product);
  const bool rendering = product != nullptr &&
                         product->members.contains(member.session) &&
                         state.role == MemberState::Role::kRendering &&
                         state.parts.contains(leave.product);
  state.role = MemberState::Role::kLeft;
  state.product.reset();
  for (Part& part : std::views::values(state.parts)) {
    part.kept.reset();
  }
  if (!rendering) {
    return 0;
  }
  // Of the passes of its blocks of the product it rendered last, in the
  // order they went out, the first it took are rendered, in its film, and
  // the rest return: those it lists, and those of blocks on their way when
  // it left, which only the record holds. Its films of the products before
  // hold every pass of their blocks.
  Part& part = state.parts.at(leave.product);
  CountTaken(state, part, *product->returns, leave.taken);
  const std::uint64_t returned =
      ReturnBlocks(part, *product->returns, leave.taken);
  product->returned += returned;
  std::uint64_t listed = 0;
  for (const device::PassBatch& range : leave.returned) {
    listed += range.size();
  }
  if (listed > returned) {
    UMBRA_LOG_WARNING(kCluster,
                      "{} returned {} passes, but holds only {} unrendered "
                      "by the coordinator's record, which it follows",
                      member.Describe(), core::FormatCount(listed),
                      core::FormatCount(returned));
  } else if (listed < returned) {
    UMBRA_LOG_DEBUG(kCluster, "{}: {} passes of blocks on their way returned",
                    member.Describe(), core::FormatCount(returned - listed));
  }
  return returned;
}

std::uint64_t Workers::ReturnBlocks(Part& part, ReturnedPasses& returns,
                                    std::uint64_t taken) {
  std::uint64_t skip = taken;
  std::uint64_t returned = 0;
  for (device::PassBatch& block : part.blocks) {
    if (skip >= block.size()) {
      skip -= block.size();
      continue;
    }
    const device::PassBatch rest{
        .first = block.first + static_cast<std::uint32_t>(skip),
        .end = block.end,
    };
    skip = 0;
    returns.Return(rest);
    returned += rest.size();
    // What is left of the block is what it rendered of it.
    block.end = rest.first;
  }
  // The blocks it rendered stay recorded, those it rendered part of cut:
  // the passes its film holds.
  std::erase_if(part.blocks,
                [](const device::PassBatch& block) { return block.IsEmpty(); });
  return returned;
}

bool Workers::HasLeft(const Member& member) {
  const std::scoped_lock lock(mutex_);
  return StateOf(member).role == MemberState::Role::kLeft;
}

void Workers::Halt() {
  {
    const std::scoped_lock lock(mutex_);
    course_ = Course::kHalted;
  }
  changed_.notify_all();
}

void Workers::StartRun() {
  if (own_ == OwnDevices::kNone && OpenMembers() == 0 && awaited_joins_ == 0) {
    UMBRA_LOG_INFO(kCluster,
                   "Waiting for a worker to join: the coordinator renders "
                   "on no device of its own");
  }
  // A worker whose join is on its way renders the run too; each such wait
  // ends within kJoinWait. A halted render starts with the workers it has,
  // none perhaps: it renders nothing more.
  while (course_ == Course::kRendering &&
         (awaited_joins_ > 0 ||
          (own_ == OwnDevices::kNone && OpenMembers() == 0))) {
    changed_.wait(mutex_);
  }
  for (const std::unique_ptr<MemberState>& state :
       std::views::values(states_)) {
    if (state->role == MemberState::Role::kReady &&
        state->link == MemberState::Link::kOpen) {
      state->role = MemberState::Role::kRendering;
    }
  }
  run_ = Run::kCommitted;
}

std::expected<void, Error> Workers::Commit(const device::ChangeSet& changes) {
  last_commit_workers_.clear();
  std::vector<Receiver> receivers;
  {
    // A member admitted late has its snapshot queued before or after this
    // change set, never during it: before, and it is among those catching
    // up; after, and the snapshot holds this commit.
    const std::scoped_lock stage_lock(stage_mutex_);
    receivers = OweChangeSet();
    internal::WireWriter payload;
    internal::WriteChangeSet(changes, payload);
    // Kept as sent, and applied to the copy of the stage once no product of
    // an earlier frame is in progress; the queues and the copy share its
    // bytes, the one copy of the change set the coordinator holds beside
    // the host copies it was written from.
    KeptChangeSet kept{
        .frame = 0,
        .payload = Shared(payload.parts()),
    };
    {
      const std::scoped_lock lock(mutex_);
      kept.frame = frames_ - 1;
    }
    QueueChangeSet(receivers, kept.payload);
    kept_.push_back(std::move(kept));
    AdvanceStage();
  }
  if (receivers.empty()) {
    return {};
  }
  // The sends are waited for outside the stage lock, which a member
  // admitted late, a rebuild, or a device of the coordinator's moving
  // forward may take meanwhile.
  return RecordSent(receivers);
}

std::vector<Workers::Receiver> Workers::OweChangeSet() {
  // One look at the roles, so that a member that catches up meanwhile is
  // counted once, as either.
  const std::scoped_lock lock(mutex_);
  if (run_ == Run::kBeforeFirstCommit) {
    StartRun();
  }
  const std::uint32_t frame = frames_++;
  // A device of the coordinator's may wait for the frame in RebuildTo, and
  // a commit with no receiver wakes nothing else.
  changed_.notify_all();
  std::vector<Receiver> receivers;
  for (const auto& [session, member] : members_) {
    MemberState& state = *states_.at(session);
    const bool renders = state.role == MemberState::Role::kRendering;
    if (!renders && (state.role != MemberState::Role::kCatchingUp ||
                     state.link != MemberState::Link::kOpen)) {
      continue;
    }
    const internal::CommitWhen when = CommitWhenFor(state, frame);
    if (when == internal::CommitWhen::kAtOnce) {
      // It commits every change set it holds up to this one.
      state.base_frame = frame;
      state.change_sets.deferred = 0;
    }
    ++state.change_sets.sent;
    state.latest_frame = frame;
    state.commit_start = member->Counters();
    receivers.push_back({
        .member = member.get(),
        .header = {.frame = frame, .commit = when},
        .renders = renders ? Renders::kYes : Renders::kNo,
    });
  }
  return receivers;
}

internal::CommitWhen Workers::CommitWhenFor(const MemberState& state,
                                            std::uint32_t frame) const {
  // Whether a product of an earlier frame is open, or reserved and on its
  // way, or may yet be reserved, the change set going out ahead of it, which
  // a member with no product yet may still move to.
  const bool earlier =
      !products_.empty() || !reserved_.empty() || opening_frame_ < frame;
  // A member catching up, or one sent no product yet while no product of an
  // earlier frame is in progress, renders nothing it could change under: it
  // commits at once, and renders from this frame on. Any other commits as
  // its devices move to the frame.
  return state.role != MemberState::Role::kRendering ||
                 (!state.last_product.has_value() && !earlier)
             ? internal::CommitWhen::kAtOnce
             : internal::CommitWhen::kWithItsFrame;
}

void Workers::QueueChangeSet(std::span<Receiver> receivers,
                             const SharedBytes& payload) {
  // Each member's sender sends it at once, so that a slow link holds up no
  // other.
  for (Receiver& receiver : receivers) {
    receiver.queued = Queue(*receiver.member, receiver.header, payload);
  }
}

std::expected<void, Error> Workers::RecordSent(
    std::span<const Receiver> receivers) {
  const std::scoped_lock lock(mutex_);
  // The figures of a commit are those of its sends, so it waits for them:
  // for a member that renders, connected, until its sender has sent it, or
  // it is lost, which closes its connections and ends a send blocked on
  // them; or until the render is halted, which needs no figures more.
  while (course_ == Course::kRendering && IsAnySending(receivers)) {
    changed_.wait(mutex_);
  }
  for (const Receiver& receiver : receivers) {
    if (auto recorded = RecordSent(receiver); !recorded.has_value()) {
      return recorded;
    }
  }
  // A member that renders now holds the frame's change set too.
  changed_.notify_all();
  return {};
}

bool Workers::IsAnySending(std::span<const Receiver> receivers) const {
  // A loop, not std::ranges::any_of: a lambda would read states_ where the
  // thread-safety analysis does not see mutex_ held.
  // NOLINTNEXTLINE(readability-use-anyofallof): see above.
  for (const Receiver& receiver : receivers) {
    if (IsSending(receiver)) {
      return true;
    }
  }
  return false;
}

bool Workers::IsSending(const Receiver& receiver) const {
  const MemberState& state = *states_.at(receiver.member->session);
  // One that reported a failure fails the commit: its send is not waited
  // for, which, should it have stopped reading too, nothing else would end.
  return receiver.renders == Renders::kYes && state.CanRender() &&
         state.data == MemberState::Link::kOpen &&
         state.dequeued < receiver.queued;
}

std::expected<void, Error> Workers::RecordSent(const Receiver& receiver) {
  const MemberState& state = StateOf(*receiver.member);
  if (receiver.renders == Renders::kNo ||
      state.role != MemberState::Role::kRendering) {
    return {};
  }
  if (state.failure.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("{}: {}", receiver.member->Describe(), *state.failure)));
  }
  // A halted render's figures leave out a send still on its way.
  if (IsSending(receiver)) {
    return {};
  }
  // Its devices commit the change set as they move to its frame: the
  // commit's figures are the send's, and its work is in its render of the
  // product it moves to the frame with.
  device::WorkerFigures figures = receiver.member->Figures();
  SetNetwork(state.commit_start, receiver.member->Counters(), figures);
  last_commit_workers_.push_back(std::move(figures));
  return {};
}

void Workers::AwaitRoomFor(const device::PassCounter& passes,
                           std::uint32_t frame) {
  const std::scoped_lock lock(mutex_);
  opening_frame_ = std::max(opening_frame_, frame);
  // A product reserved and not opened yet, its Render on its way, takes the
  // room it was reserved for; one stopped first, as a halted render's,
  // never opens.
  std::erase_if(reserved_, [](const auto& reserved) {
    return reserved.first->IsStopped();
  });
  // A halted render opens no product: the reservation is erased as its
  // counter, stopped, is.
  while (course_ == Course::kRendering && (!reserved_.empty() || !HasRoom())) {
    changed_.wait(mutex_);
    std::erase_if(reserved_, [](const auto& reserved) {
      return reserved.first->IsStopped();
    });
  }
  reserved_.insert_or_assign(&passes, Reservation{
                                          .number = next_product_++,
                                          .frame = frame,
                                      });
}

bool Workers::HasRoom() const {
  if (products_.empty() || std::ranges::all_of(products_, [](const auto& open) {
        return open.second->returns->IsAllReported();
      })) {
    return true;
  }
  bool any = false;
  for (const std::unique_ptr<MemberState>& state :
       std::views::values(states_)) {
    if (state->role == MemberState::Role::kCatchingUp &&
        state->link == MemberState::Link::kOpen &&
        !state->failure.has_value()) {
      any = true;
    }
    if (!state->CanRender()) {
      continue;
    }
    any = true;
    if (IsWaiting(*state)) {
      return true;
    }
  }
  // With no worker to render it, the product ends at once.
  return !any;
}

bool Workers::IsWaiting(const MemberState& state) const {
  if (!state.product.has_value()) {
    return true;
  }
  const auto part = state.parts.find(*state.product);
  const Product* const UMBRA_NULLABLE product = Find(*state.product);
  return part != state.parts.end() && part->second.kept.has_value() &&
         product != nullptr && !product->returns->HasPassAtHand();
}

std::expected<void, Error> Workers::Render(const device::FrameParameters& frame,
                                           device::PassCounter& passes,
                                           device::HostFilm& film,
                                           device::BatchLog& /*batches*/) {
  const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
  if (!layout.has_value()) {
    const std::scoped_lock lock(mutex_);
    reserved_.erase(&passes);
    return {};
  }
  const std::uint32_t number = OpenProduct(frame, *layout, passes, film);
  changed_.notify_all();
  FlushOutboxes();
  CopyRound round;
  auto received = AwaitFilms(number, frame.copies, round);
  const std::vector<std::uint32_t> numbers =
      EndProduct(number, received.transform([](const auto& /*films*/) {}));
  if (!received.has_value()) {
    Forget(numbers);
    return std::unexpected(received.error());
  }
  auto merged = MergeFilms(*received, passes, *layout, film, round.written);
  Forget(numbers);
  return merged;
}

std::uint32_t Workers::OpenProduct(const device::FrameParameters& frame,
                                   const device::FilmLayout& layout,
                                   device::PassCounter& passes,
                                   device::HostFilm& film) {
  const std::scoped_lock lock(mutex_);
  Reservation reservation{
      .number = 0,
      .frame = frames_ > 0 ? frames_ - 1 : 0,
  };
  if (const auto reserved = reserved_.extract(&passes); !reserved.empty()) {
    reservation = reserved.mapped();
  } else {
    reservation.number = next_product_++;
  }
  // Before any block is taken: the coordinator's devices go on to the
  // returned passes once the counter has none. The counter keeps them, so
  // that they are gone with it, once the product is finished.
  ReturnedPasses* const returns = &passes.ContinueWith(
      std::make_unique<ReturnedPasses>(passes, mutex_, changed_, return_bell_));
  products_.emplace(reservation.number, std::make_unique<Product>(Product{
                                            .number = reservation.number,
                                            .frame_number = reservation.frame,
                                            .layout = layout,
                                            .frame = &frame,
                                            .passes = &passes,
                                            .returns = returns,
                                            .returned = 0,
                                            .members = {},
                                            .joining = Product::Joining::kOpen,
                                            .stint_of = std::nullopt,
                                            .stints = {},
                                            .taken = {},
                                            .film = &film,
                                            .copied = {},
                                        }));
  Reassign();
  return reservation.number;
}

std::expected<std::vector<Workers::TakenFilm>, Error> Workers::AwaitFilms(
    std::uint32_t number, const device::CopyRequest* UMBRA_NULLABLE copies,
    CopyRound& round) {
  while (true) {
    auto wait = AwaitChange(number, copies, round);
    if (!wait.has_value()) {
      return std::unexpected(std::move(wait.error()));
    }
    if (wait->next == FilmsWait::Next::kSettled) {
      return std::move(wait->films);
    }
    Answer(*wait);
  }
}

void Workers::Answer(const FilmsWait& wait) {
  switch (wait.next) {
    case FilmsWait::Next::kSettled:
      return;
    case FilmsWait::Next::kAsk:
      FlushOutboxes();
      return;
    case FilmsWait::Next::kLose:
      LoseSilent(wait.silent);
      return;
  }
}

void Workers::LoseSilent(std::span<const Member* const> silent) {
  for (const Member* const member : silent) {
    Lose(*member, std::format("it sent nothing towards the copy of its film a "
                              "checkpoint asked for, for {}",
                              core::FormatDuration(kSilence)));
  }
}

std::expected<Workers::FilmsWait, Error> Workers::AwaitChange(
    std::uint32_t number, const device::CopyRequest* UMBRA_NULLABLE copies,
    CopyRound& round) {
  const std::scoped_lock lock(mutex_);
  Product& product = *products_.at(number);
  // One wait for every way the product ends: each change of what it looks
  // at wakes changed_. The counter's last pass is seen through a device of
  // the coordinator's, which wakes it once it has taken from the returned
  // passes. A copy request wakes nothing, nor does a member's silence: the
  // wait looks at them every kPoll.
  while (true) {
    auto pending = TakeStintFilms(product, product.taken);
    if (!pending.has_value()) {
      return std::unexpected(std::move(pending.error()));
    }
    if (!*pending && IsSettled(product)) {
      product.joining = Product::Joining::kClosed;
      FilmsWait settled;
      settled.films = std::ranges::to<std::vector<TakenFilm>>(
          std::views::values(product.taken));
      return settled;
    }
    if (std::optional<FilmsWait> wait = LookAtCopies(product, copies, round)) {
      return *std::move(wait);
    }
    changed_.wait_for(mutex_, kPoll);
  }
}

bool Workers::IsSettled(const Product& product) const {
  // Every film is in. A member that still holds passes of it may yet
  // return them, with a leave on its way, and one that catches up may yet
  // move to it while the passes are not spent; spent, they stay so. With
  // devices of its own, passes returned that no worker will render wait
  // for a device of the coordinator's to come back for them.
  return product.returns->IsSpent() ||
         (!HasWorkerToWaitFor(product) &&
          (own_ == OwnDevices::kNone || !product.returns->HasReturned()));
}

std::optional<Workers::FilmsWait> Workers::LookAtCopies(
    Product& product, const device::CopyRequest* UMBRA_NULLABLE copies,
    CopyRound& round) {
  if (copies == nullptr) {
    return std::nullopt;
  }
  // Only a checkpoint's requests are answered: a display's, every few
  // hundred milliseconds, would have every worker send its whole film as
  // often.
  const std::uint64_t raised = copies->checkpoint_generation();
  if (round.asked == 0 && raised > round.answered) {
    round.asked = raised;
    AskCopies(product, round.asked);
    FilmsWait ask;
    ask.next = FilmsWait::Next::kAsk;
    return ask;
  }
  if (round.asked == 0) {
    return std::nullopt;
  }
  if (IsCopyAnswered(product, round.asked) && product.film != nullptr) {
    WriteAnswer(product, round);
    return std::nullopt;
  }
  if (std::vector<const Member*> silent = SilentOnCopy(product, round.asked);
      !silent.empty()) {
    FilmsWait lose;
    lose.next = FilmsWait::Next::kLose;
    lose.silent = std::move(silent);
    return lose;
  }
  return std::nullopt;
}

void Workers::WriteAnswer(Product& product, CopyRound& round) {
  // Under the lock, though the merge takes a while once per checkpoint: a
  // member whose copy it holds and which is lost meanwhile would give back
  // passes its copy holds to the others, and the film hold them twice;
  // once it is written, DropCopyOf empties it first.
  const GatheredCopy copy = GatherCopy(product);
  WriteCopy(copy, product.layout, *product.film, round.asked);
  product.copied = copy.copied;
  round.answered = round.asked;
  round.asked = 0;
  round.written = CopyRound::Written::kYes;
  // A checkpoint that waits for the copy waits no more.
  if (product.frame->copies != nullptr) {
    product.frame->copies->Answered();
  }
}

std::vector<Workers::Product*> Workers::WithStints(
    const Product& product) const {
  std::vector<Product*> all = {products_.at(product.number).get()};
  for (const std::uint32_t stint : product.stints) {
    all.push_back(products_.at(stint).get());
  }
  return all;
}

std::vector<Workers::AskedPart> Workers::PartsToAsk(const Product& product) {
  std::vector<AskedPart> parts;
  for (const Product* const rendered : WithStints(product)) {
    parts.append_range(PartsToAskIn(product, *rendered));
  }
  return parts;
}

std::vector<Workers::AskedPart> Workers::PartsToAskIn(const Product& product,
                                                      const Product& rendered) {
  std::vector<AskedPart> parts;
  for (const auto& [session, member] : rendered.members) {
    MemberState& state = *states_.at(session);
    const auto part = state.parts.find(rendered.number);
    // A member lost, left, or failed is waited for no more, one whose film
    // is in answers with it, and one handed no block of it holds nothing
    // to copy.
    if (product.taken.contains({session, rendered.number}) ||
        !state.CanRender() || part == state.parts.end() ||
        part->second.blocks.empty()) {
      continue;
    }
    parts.push_back({
        .member = member,
        .number = rendered.number,
        .part = &part->second,
    });
  }
  return parts;
}

void Workers::AskCopies(const Product& product, std::uint64_t request) {
  const auto now = clock_();
  for (const AskedPart& asked : PartsToAsk(product)) {
    Part& part = *asked.part;
    part.copy_asked = request;
    part.copy_heard = now;
    part.copy_bytes = asked.member->data->figures().received_bytes;
    internal::WireWriter out;
    internal::WriteFilmRequest({.product = asked.number, .request = request},
                               out);
    StateOf(*asked.member)
        .outbox.push_back(Outgoing::Of(MessageKind::kFilmRequest, out));
  }
}

bool Workers::IsCopyAnswered(const Product& product, std::uint64_t request) {
  // A member that moved to the product after the request was not asked.
  return std::ranges::all_of(PartsToAsk(product),
                             [request](const AskedPart& asked) {
                               return IsPartAnswered(*asked.part, request);
                             });
}

bool Workers::IsPartAnswered(const Part& part, std::uint64_t request) {
  // A part that moved to the product after the request was not asked.
  return part.copy_asked < request ||
         (part.copy != nullptr && part.copy->request >= request);
}

std::vector<const Workers::Member*> Workers::SilentOnCopy(
    const Product& product, std::uint64_t request) {
  const auto now = clock_();
  std::vector<const Member*> silent;
  for (const AskedPart& asked : PartsToAsk(product)) {
    Part& part = *asked.part;
    if (IsPartAnswered(part, request)) {
      continue;
    }
    // A film on a slow link may take longer than kSilence to arrive: each
    // byte it carries is heard, as a message is (liveness.h).
    const std::uint64_t bytes = asked.member->data->figures().received_bytes;
    if (bytes != part.copy_bytes) {
      part.copy_bytes = bytes;
      part.copy_heard = now;
    } else if (now - part.copy_heard > kSilence) {
      silent.push_back(asked.member);
    }
  }
  return silent;
}

Workers::GatheredCopy Workers::GatherCopy(const Product& product) const {
  // In the order of session ids, and of a member's stints after its first
  // render of the product, as the merge at the product's end takes them.
  std::map<std::pair<std::uint32_t, std::uint32_t>, const MemberState*> keys;
  for (const Product* const rendered : WithStints(product)) {
    for (const std::uint32_t session : std::views::keys(rendered->members)) {
      keys.emplace(std::pair{session, rendered->number},
                   states_.at(session).get());
    }
  }
  GatheredCopy gathered;
  for (const auto& [key, state] : keys) {
    GatherPart(product, key, *state, gathered);
  }
  return gathered;
}

void Workers::GatherPart(const Product& product,
                         const std::pair<std::uint32_t, std::uint32_t>& key,
                         const MemberState& state, GatheredCopy& gathered) {
  const auto& [session, number] = key;
  const auto part = state.parts.find(number);
  if (part == state.parts.end()) {
    return;
  }
  // A film taken in holds the first passes of the member's blocks, as at
  // the product's end; one that will never come holds nothing, its passes
  // gone back.
  if (const auto taken = product.taken.find(key);
      taken != product.taken.end()) {
    const Film* const UMBRA_NULLABLE film = taken->second.film;
    if (film == nullptr || film->passes == 0) {
      return;
    }
    AddFirstPasses(part->second.blocks, film->passes, gathered.ranges);
    gathered.films.push_back({
        .session = session,
        .film = {.means = film->means, .passes = film->passes},
    });
    return;
  }
  // A member lost has given its passes back: its copy would hold them
  // twice.
  const std::shared_ptr<const Copy>& copy = part->second.copy;
  if (state.role == MemberState::Role::kLost || copy == nullptr ||
      copy->ranges.passes() == 0) {
    return;
  }
  gathered.ranges.Add(copy->ranges);
  gathered.films.push_back({
      .session = session,
      .film = {.means = copy->means, .passes = copy->ranges.passes()},
  });
  gathered.copied.insert(session);
}

void Workers::WriteCopy(const GatheredCopy& copy,
                        const device::FilmLayout& layout,
                        device::HostFilm& film, std::uint64_t request) {
  // A member's films of its stints fold into one, as at the product's end.
  GatheredFilms folded;
  for (const SessionFilm& one : copy.films) {
    AddFilm(one.session, one.film, folded);
  }
  const bool held = copy.ranges.passes() > 0;
  // The merge never fails.
  std::ignore = film.Write(
      held ? layout.floats : 0, copy.ranges,
      [&](std::span<float> into) {
        if (held) {
          MergeInSessionOrder(folded.films, layout, into);
        }
        return std::expected<void, Error>();
      },
      request);
}

void Workers::DropCopyOf(std::uint32_t session, std::uint32_t number) {
  const Product* const UMBRA_NULLABLE rendered = Find(number);
  if (rendered == nullptr) {
    return;
  }
  Product* const UMBRA_NULLABLE product =
      Find(rendered->stint_of.value_or(number));
  if (product == nullptr || product->film == nullptr ||
      !product->copied.contains(session)) {
    return;
  }
  // The answer it was is answered: the checkpoint that waits for it holds
  // none of the workers' passes, rather than some twice.
  std::ignore = product->film->Write(0, device::PassRanges(), CopyNothing);
  product->copied.clear();
}

std::expected<bool, Error> Workers::TakeStintFilms(
    Product& product,
    std::map<std::pair<std::uint32_t, std::uint32_t>, TakenFilm>& taken) {
  auto pending = TakeFilms(product, taken);
  // The films of its stints, those begun since the last look included.
  for (std::size_t index = 0;
       pending.has_value() && index < product.stints.size(); ++index) {
    const auto in_stint =
        TakeFilms(*products_.at(product.stints.at(index)), taken);
    if (!in_stint.has_value() || *in_stint) {
      pending = in_stint;
    }
  }
  return pending;
}

std::expected<bool, Error> Workers::TakeFilms(
    Product& product,
    std::map<std::pair<std::uint32_t, std::uint32_t>, TakenFilm>& taken) {
  bool pending = false;
  for (const auto& [session, member] : product.members) {
    const std::pair key{session, product.number};
    if (taken.contains(key)) {
      continue;
    }
    MemberState& state = *states_.at(session);
    if (state.failure.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("{}: {}", member->Describe(), *state.failure)));
    }
    const auto film = state.films.find(product.number);
    // Lost before its film was taken in, its passes have gone back, every
    // one: the film would merge them twice. One whose data connection
    // closed after it left owes none; see ReturnUnfilmed.
    TakenFilm taken_film{.member = member, .number = product.number};
    if (state.role == MemberState::Role::kLost ||
        (film == state.films.end() &&
         state.data == MemberState::Link::kClosed)) {
      product.returned += ReturnUnfilmed(session, state, product);
      taken.emplace(key, taken_film);
      continue;
    }
    if (film == state.films.end()) {
      pending = true;
      continue;
    }
    if (auto taken_in = TakeIn(*member, state, product, film->second);
        !taken_in.has_value()) {
      return std::unexpected(std::move(taken_in.error()));
    }
    taken_film.film = &film->second;
    taken.emplace(key, taken_film);
  }
  return pending;
}

std::expected<void, Error> Workers::TakeIn(const Member& member,
                                           MemberState& state,
                                           const Product& product,
                                           const Film& film) {
  if (film.passes > 0 && film.means.size() != product.layout.floats) {
    return std::unexpected(
        Error(ErrorCode::kOutOfRange,
              std::format("{}: its film holds {} floats, not the product's {}",
                          member.Describe(), film.means.size(),
                          product.layout.floats)));
  }
  Part& part = state.parts[product.number];
  // A film of more passes than were handed out would have the counter count
  // and release passes it never held.
  if (film.passes > part.Handed()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{}: its film holds {} passes, of {} handed to it",
                          member.Describe(), film.passes, part.Handed())));
  }
  if (film.passes > part.counted) {
    product.returns->Count(film.passes - part.counted);
    part.counted = film.passes;
  }
  // Its passes reach the merge: no failure of the member's can take them
  // back any more.
  product.returns->Release(film.passes);
  part.filmed = film.passes;
  return {};
}

std::uint64_t Workers::ReturnUnfilmed(std::uint32_t session, MemberState& state,
                                      const Product& product) {
  // A member that left sent every film it owes before its leave, and one
  // lost has given its passes back already, so this gives back none but
  // when a film went missing: the passes it held go back as a lost one's.
  DropCopyOf(session, product.number);
  const auto part = state.parts.find(product.number);
  return part == state.parts.end() ? 0
                                   : ReturnLost(part->second, *product.returns);
}

bool Workers::HasWorkerToWaitFor(const Product& product) const {
  for (const std::unique_ptr<MemberState>& state :
       std::views::values(states_)) {
    if (state->link != MemberState::Link::kOpen || state->failure.has_value()) {
      continue;
    }
    if (state->role == MemberState::Role::kCatchingUp) {
      return true;
    }
    if (state->role != MemberState::Role::kRendering) {
      continue;
    }
    if (IsOn(*state, product) || CanMoveTo(*state, product) ||
        CanGoBackTo(*state, product) || IsHoldingPassesOf(*state, product)) {
      return true;
    }
  }
  return false;
}

bool Workers::IsHoldingPassesOf(const MemberState& state,
                                const Product& product) {
  return std::ranges::any_of(state.parts, [&product](const auto& entry) {
    const auto& [number, part] = entry;
    return (number == product.number ||
            std::ranges::contains(product.stints, number)) &&
           part.Handed() > part.counted;
  });
}

std::vector<std::uint32_t> Workers::EndProduct(
    std::uint32_t number, const std::expected<void, Error>& rendered) {
  std::uint64_t returned = 0;
  bool spent = false;
  std::vector<std::uint32_t> numbers = {number};
  {
    const std::scoped_lock lock(mutex_);
    Product& product = *products_.at(number);
    returned = product.returned;
    // No block can come back now: the coordinator's devices stop waiting.
    product.returns->ForgetHeld();
    spent = product.returns->IsSpent();
    product.joining = Product::Joining::kClosed;
    // Gone from the open products, with its stints, a request kept for it
    // gets an empty block.
    const std::unique_ptr<Product> closed =
        std::move(products_.extract(number).mapped());
    for (const std::uint32_t stint : closed->stints) {
      returned += products_.at(stint)->returned;
      products_.erase(stint);
      numbers.push_back(stint);
    }
    Reassign();
  }
  changed_.notify_all();
  FlushOutboxes();
  // A render that failed has said why already.
  if (rendered.has_value() && own_ == OwnDevices::kNone && returned > 0 &&
      !spent) {
    UMBRA_LOG_WARNING(kCluster,
                      "product {}: the workers that left returned passes "
                      "no worker was left to render; it has fewer samples "
                      "than it asks for",
                      number);
  }
  return numbers;
}

void Workers::Forget(std::span<const std::uint32_t> numbers) {
  const std::scoped_lock lock(mutex_);
  for (const std::unique_ptr<MemberState>& state :
       std::views::values(states_)) {
    for (const std::uint32_t number : numbers) {
      state->parts.erase(number);
      state->films.erase(number);
    }
  }
}

Workers::GatheredFilms Workers::GatherFilms(std::span<const TakenFilm> films,
                                            const device::PassCounter& passes) {
  const std::scoped_lock lock(mutex_);
  std::vector<device::WorkerFigures> figures;
  GatheredFilms gathered;
  // The films come in the order of session ids, a member's stints after its
  // first render of the product: each film of a member after its first
  // folds into the one gathered, as the merge folds two members' films.
  std::optional<std::uint32_t> last_figured;
  for (const TakenFilm& taken : films) {
    if (taken.film == nullptr) {
      continue;
    }
    const MemberState& state = StateOf(*taken.member);
    const Part& part = state.parts.at(taken.number);
    const std::uint32_t session = taken.member->session;
    // A worker lost once its film was taken in has no figures of it, but
    // its film is merged: the passes it holds did not go back. One that
    // left counts, with the film it sent.
    if (state.role != MemberState::Role::kLost) {
      AddFigures(session, FiguresOf(taken, *taken.film, part), last_figured,
                 figures);
    }
    // Its devices take the passes of its blocks in the order the blocks
    // arrived, so its film holds the first passes of its blocks recorded.
    AddFirstPasses(part.blocks, taken.film->passes, gathered.ranges);
    gathered.passes += taken.film->passes;
    AddFilm(session, {.means = taken.film->means, .passes = taken.film->passes},
            gathered);
  }
  render_workers_.insert_or_assign(&passes, std::move(figures));
  return gathered;
}

void Workers::AddFilm(std::uint32_t session, const device::FilmView& film,
                      GatheredFilms& gathered) {
  if (gathered.films.empty() || gathered.films.back().session != session) {
    gathered.films.push_back({.session = session, .film = film});
    return;
  }
  device::FilmView& before = gathered.films.back().film;
  const std::vector<float>& combined =
      gathered.combined.emplace_back(device::CombineFilms(before, film));
  before = {.means = combined, .passes = before.passes + film.passes};
}

std::expected<void, Error> Workers::MergeFilms(
    std::span<const TakenFilm> films, const device::PassCounter& passes,
    const device::FilmLayout& layout, device::HostFilm& film,
    CopyRound::Written written) {
  const GatheredFilms gathered = GatherFilms(films, passes);
  if (gathered.passes == 0) {
    // A copy written while the product rendered may hold passes that went
    // back since, and that another device merges.
    if (written == CopyRound::Written::kYes) {
      return film.Write(0, device::PassRanges(), CopyNothing);
    }
    return {};
  }
  // Outside the lock: the films stay put until Forget.
  return film.Write(layout.floats, gathered.ranges, [&](std::span<float> into) {
    MergeInSessionOrder(gathered.films, layout, into);
    return std::expected<void, Error>();
  });
}

device::WorkerFigures Workers::FiguresOf(const TakenFilm& taken,
                                         const Film& film, const Part& part) {
  device::WorkerFigures figures = taken.member->Figures();
  SetNetwork(part.start, taken.member->Counters(), figures);
  figures.passes = film.passes;
  figures.work = film.work;
  figures.rendering = film.rendering;
  return figures;
}

bool Workers::HasReturnedPasses(const device::PassCounter& passes) {
  const std::scoped_lock lock(mutex_);
  const Product* const UMBRA_NULLABLE product = FindOpened(passes);
  return product != nullptr && product->returns->HasReturned();
}

const Workers::Product* UMBRA_NULLABLE
Workers::FindOpened(const device::PassCounter& passes) const {
  const auto found = std::ranges::find_if(products_, [&](const auto& open) {
    return open.second->passes == &passes && !open.second->stint_of.has_value();
  });
  return found == products_.end() ? nullptr : found->second.get();
}

std::expected<void, Error> Workers::RebuildTo(const device::PassCounter& passes,
                                              device::Device& device,
                                              std::uint32_t held) {
  std::uint32_t frame = 0;
  {
    const std::scoped_lock lock(mutex_);
    // The render commits a frame on this device from a thread of its own,
    // which may come after the coordinator's device has committed it.
    while (frames_ <= held && !passes.IsStopped()) {
      changed_.wait(mutex_);
    }
    const Product* const UMBRA_NULLABLE product = FindOpened(passes);
    if (frames_ <= held || product == nullptr) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("{}: no frame to rebuild its render data to",
                            device.name())));
    }
    frame = product->frame_number;
    rewound_.insert_or_assign(&device, frame);
  }
  auto rebuilt = CommitRebuild(device, frame, held);
  if (!rebuilt.has_value()) {
    const std::scoped_lock lock(mutex_);
    rewound_.erase(&device);
  }
  return rebuilt;
}

std::expected<void, Error> Workers::CommitRebuild(device::Device& device,
                                                  std::uint32_t frame,
                                                  std::uint32_t held) {
  std::vector<std::byte> bytes;
  {
    // The copy holds still while the rebuild is written from it; the device
    // commits it outside the lock, from bytes of its own.
    const std::scoped_lock stage_lock(stage_mutex_);
    AdvanceStage();
    if (stage_frame_ != frame) {
      return std::unexpected(Error(
          ErrorCode::kUnavailable,
          std::format("{}: its render data could not be rebuilt to frame {}: "
                      "the copy of the stage holds frame {}",
                      device.name(), frame, stage_frame_)));
    }
    const auto ids = HeldAfter(*stage_, kept_, held);
    if (!ids.has_value()) {
      return std::unexpected(ids.error());
    }
    internal::WireWriter body;
    stage_->WriteRebuild(*ids, body);
    bytes = Concatenated(body.parts());
  }
  const auto rebuild = internal::ReadChangeSet(bytes);
  if (!rebuild.has_value()) {
    return std::unexpected(rebuild.error());
  }
  UMBRA_LOG_DEBUG(kCluster, "{}: its render data rebuilt from frame {} to {}",
                  device.name(), held, frame);
  return device.Commit(rebuild->view());
}

std::expected<void, Error> Workers::MoveForward(device::Device& device,
                                                std::uint32_t held) {
  std::uint32_t from = 0;
  {
    const std::scoped_lock lock(mutex_);
    const auto found = rewound_.find(&device);
    if (found == rewound_.end()) {
      return std::unexpected(Error(
          ErrorCode::kInternal,
          std::format("{}: moved forward, but not rebuilt", device.name())));
    }
    from = found->second;
  }
  auto moved = CommitKept(device, from, held);
  const std::scoped_lock lock(mutex_);
  rewound_.erase(&device);
  return moved;
}

std::expected<void, Error> Workers::CommitKept(device::Device& device,
                                               std::uint32_t from,
                                               std::uint32_t held) {
  // Read under the stage lock into storage of their own, and committed
  // outside it, so that no commit, admission or rebuild waits for the
  // device. The copy stays at `from`, rewound_ pinning it, so every change
  // set after it is kept.
  std::expected<std::vector<internal::ReceivedChangeSet>, Error> later;
  {
    const std::scoped_lock stage_lock(stage_mutex_);
    later = ReadKept(kept_, from, held);
  }
  if (!later.has_value()) {
    return std::unexpected(std::move(later.error()));
  }
  for (const internal::ReceivedChangeSet& changes : *later) {
    if (auto committed = device.Commit(changes.view());
        !committed.has_value()) {
      return committed;
    }
  }
  return {};
}

std::vector<device::WorkerFigures> Workers::TakeRenderWorkers(
    const device::PassCounter& passes) {
  const std::scoped_lock lock(mutex_);
  const auto taken = render_workers_.extract(&passes);
  if (taken.empty()) {
    return {};
  }
  return std::move(taken.mapped());
}

}  // namespace umbra::remote
