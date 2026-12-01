// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator drives its workers; the run is explained in
// include/umbra/remote/workers.h.
//
// 1. A thread accepts the workers that connect, each as a Member with a
//    thread of its own, which waits for its join, admits it, as a worker
//    that renders the run when it joined before the first commit, then
//    reads its control connection until it closes. Another thread sends every
//    member a heartbeat each second.
// 2. A member admitted after the first commit catches up: under the stage
//    lock, it is counted as owed one change set, and the snapshot of the
//    copy of the stage goes out on its data connection.
// 3. Commit takes the stage lock, then the members that render; at the
//    first commit, every member still connected, after waiting for the
//    joins on their way, and for one when the coordinator has no device of
//    its own. It takes the counters of every member's connections, then
//    applies the change set to the copy of the stage, writes it
//    once, as parts that view the host copies, counts it owed by the members
//    that render and those catching up, sends it to them at once, each from
//    a thread of its own, and releases the stage lock. It then waits until
//    every member that renders has answered every change set it was sent,
//    and keeps each one's figures: the difference of its counters, and the
//    work time its answer gives (include/umbra/device/worker_figures.h).
// 4. Render records the product, its counter, its frame parameters and the
//    members it goes to, with the counters of each one's connections as it
//    joins the product, then sends them the product. The readers count the
//    passes a member says it has taken into the product's progress, and
//    answer each request for a block, under the lock, with a block taken
//    from the counter, returned ranges first, which they record in the
//    member's state and its outbox. Once the lock is released, they send
//    the outbox under the member's send lock, so that the member receives
//    its blocks in the order recorded and no thread waits on a socket under
//    the lock. A request the counter has no pass for is kept, unless the
//    counter is spent, when an empty block answers it; whenever a request or a
//    leave may have changed that, every request kept that can now be answered
//    is. A reader whose member catching up has answered every change set it
//    owes makes it one that renders, and, unless the counter is spent, one the
//    product goes to, and sends it the product.
// 5. Render then waits, on changed_ alone, for the film of each member the
//    product goes to, reading each from its data connection as soon as one
//    is due, until the passes are spent or no worker can take part in the
//    product any more. A device of the coordinator's wakes that wait once
//    it has taken from the returned passes, or found none; every change of
//    a member's state wakes it too. Then it forgets the product, so a late
//    request gets an empty block, and merges the films in the order of
//    session ids into its own, keeping each member's figures: the passes
//    and the render time its film gives, and the difference of its
//    counters. However it ends, it has the returned passes
//    hold no block any more, so that no device of the coordinator waits for
//    one.
// 6. A leave makes the member one that left. Of the blocks recorded for
//    it, the first passes, as many as it says it took, are counted as
//    rendered, and the rest are returned ranges. The leave is answered
//    with the end of the run, after which the member closes, once the film
//    it sent before the leave is read: by its reader, unless Render read
//    it first, each under the member's film lock. Its close may then reset
//    the connection, but drops nothing still to be read. A member that
//    left is no failure when its connections close, its film is of no pass
//    when none came, and the commits, products and films after skip it.
// 7. A member is lost when its reader finds its control connection closed,
//    or nothing waiting and nothing heard for kSilence; when Render finds
//    its data connection closed before it left; or when a send to it
//    fails. Under the lock, unless it left or the run has ended, it
//    becomes one lost, its link closed, and gives back the passes of its
//    blocks after those of a film taken in: recalled when it counted them,
//    returned when held. The requests kept are answered, its connections
//    closed, so that its reader and a read of its film end, and the blocks
//    recorded go out. A film read once it is lost is dropped, under its
//    film lock.
// 8. The destructor stops both threads, sends every member the end of the
//    run, waits up to kGoodbyeWait for each to close its connections, then
//    closes them and joins the readers.

#include "umbra/remote/workers.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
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
#include "umbra/core/floating_point.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/worker_figures.h"
#include "umbra/remote/films.h"
#include "umbra/remote/liveness.h"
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

// The film of product `number` that `received` holds, checked against
// `layout`; none for a film of an earlier product, which a worker sends
// when a product ends before its own.
std::expected<std::optional<internal::FilmMessage>, Error> FilmIn(
    const cluster::Received& received UMBRA_LIFETIMEBOUND, std::uint32_t number,
    const device::FilmLayout& layout) {
  if (received.kind != MessageKind::kFilm) {
    return std::unexpected(
        Error(ErrorCode::kOutOfRange,
              std::format("it sent a {} message on its data connection",
                          cluster::MessageKindName(received.kind))));
  }
  auto film = internal::ReadFilm(received.payload);
  if (!film.has_value()) {
    return std::unexpected(film.error());
  }
  if (film->header.product != number) {
    return std::nullopt;
  }
  if (film->header.passes > 0 && film->header.floats != layout.floats) {
    return std::unexpected(
        Error(ErrorCode::kOutOfRange,
              std::format("its film holds {} floats, not the product's {}",
                          film->header.floats, layout.floats)));
  }
  return *film;
}

// `names`, separated by commas, for messages.
std::string Listed(std::span<const std::string> names) {
  std::string listed;
  for (const std::string& name : names) {
    listed += listed.empty() ? name : ", " + name;
  }
  return listed;
}

// `error`, its message led by `who`.
Error Naming(std::string_view who, const Error& error) {
  return {error.code(), std::format("{}: {}", who, error.message())};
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
}  // namespace

struct Workers::Member {
  // The fields below are set before the member is published in members_,
  // and only read after, from any thread, but the film and the locks.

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

  // Held while its data connection is read for a film, by Render or by
  // the reader of its leave, so that each film is read once; the film
  // below is written under it.
  std::mutex film_mutex;
  // Its film of the product, the passes the film averages, and the number
  // of the product it is of, once read; Render reads them once it has
  // taken film_mutex after the film was read.
  struct Film {
    // The means, laid out as the product's FilmLayout.
    std::vector<float> means;
    // The passes they average.
    std::uint64_t passes = 0;
    // The worker's render of the product, on its machine.
    std::chrono::nanoseconds work{0};
    // Each of its devices' time rendering the product's batches.
    std::vector<std::chrono::nanoseconds> rendering;
    // The product whose film this is; none before the first.
    std::optional<std::uint32_t> product;
  };

  // See Film.
  Film film;
  // Held while blocks go out on its control connection, so that they leave
  // in the order they were recorded in (MemberState::outbox). Taken before
  // mutex_, never after.
  std::mutex send_mutex;

  // Reads its control connection; declared last, so that it is joined
  // before the rest is destroyed.
  std::jthread reader;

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

  // Whether its connections are open.
  enum class Link : std::uint8_t {
    // Open.
    kOpen,
    // Closed, by either end, or failed.
    kClosed,
  };

  // See Role.
  Role role = Role::kReady;
  // See Link.
  Link link = Link::kOpen;
  // The change sets sent to it, the snapshot among them, and those it has
  // answered, counted.
  struct ChangeSets {
    // Sent.
    std::uint64_t sent = 0;
    // Answered: it holds the stage of the last commit once all are.
    std::uint64_t answered = 0;
  };

  // See ChangeSets.
  ChangeSets change_sets;
  // What its connections had carried as the last commit sent it its change
  // set, and as it joined the product rendering.
  LinkCounters commit_start;
  LinkCounters product_start;
  // Its answer to the change set it answered last.
  std::optional<std::expected<internal::CommittedMessage, Error>> committed;
  // What it said failed, if it did.
  std::optional<std::string> failure;
  // The passes of the product it has counted into the progress.
  std::uint64_t counted = 0;
  // The passes of its film of the product, once Render has taken the film
  // in: the first of its blocks, those that reach the merge.
  std::uint64_t filmed = 0;
  // The blocks of the product handed to it, in the order sent, which is
  // the order it takes them in: its first `counted` passes are rendered,
  // and the rest may come back.
  std::vector<device::PassBatch> blocks;
  // Its request for a block that the counter had no pass for, kept until
  // it has one or is spent.
  std::optional<internal::BlockRequest> kept;
  // The blocks recorded for it and not sent yet, in the order recorded:
  // FlushBlocks sends them outside mutex_, so that no thread that takes
  // mutex_ waits on its socket.
  std::vector<internal::BlockMessage> outbox;

  // The passes of the blocks handed to it in the product.
  [[nodiscard]] std::uint64_t Handed() const {
    std::uint64_t handed = 0;
    for (const device::PassBatch& block : blocks) {
      handed += block.size();
    }
    return handed;
  }

  // Whether a commit still waits for its answer: a change set sent to it
  // is unanswered, and it has neither failed, closed nor left.
  [[nodiscard]] bool IsAwaitingAnswer() const {
    return change_sets.answered < change_sets.sent && !failure.has_value() &&
           link == Link::kOpen && role != Role::kLeft;
  }

  // Starts it on a product, its connections having carried `counters`:
  // nothing counted, handed, kept or to send yet.
  void BeginProduct(const LinkCounters& counters) {
    product_start = counters;
    counted = 0;
    filmed = 0;
    blocks.clear();
    kept.reset();
    outbox.clear();
  }
};

struct Workers::Product {
  // Its number in the run.
  std::uint32_t number = 0;
  // How its films are laid out.
  device::FilmLayout layout;
  // The passes that workers which left returned.
  std::uint64_t returned = 0;
  // Its frame parameters, valid while Render runs; never null.
  const device::FrameParameters* frame;
  // The members it is sent to, by session id: those that rendered as it
  // started, and those that caught up while its counter was not spent.
  std::map<std::uint32_t, Member*> members;
  // Whether a member that catches up may still join it.
  enum class Joining : std::uint8_t {
    // It may.
    kOpen,
    // Its end is settled: none joins it any more.
    kClosed,
  };

  // See Joining.
  Joining joining = Joining::kOpen;
};

struct Workers::DueFilm {
  // The product it is of.
  std::uint32_t number = 0;
  // How it is laid out.
  device::FilmLayout layout;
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
  return workers;
}

Workers::Workers(cluster::Listener& listener, OwnDevices own, Clock clock)
    : listener_(&listener),
      own_(own),
      clock_(std::move(clock)),
      stage_(std::make_unique<internal::StageCopy>()) {}

Workers::~Workers() {
  for (std::jthread* thread : {&accepting_, &beating_}) {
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
  member.control->Close();
  member.data->Close();
  if (member.reader.joinable()) {
    member.reader.join();
  }
}

void Workers::Accept(const std::stop_token& stop) {
  core::ConfigureThreadFloatingPoint();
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
    joining.reader = std::jthread(
        [this, &joining](const std::stop_token& end) { Serve(joining, end); });
  }
}

void Workers::Serve(Member& member, const std::stop_token& stop) {
  core::ConfigureThreadFloatingPoint();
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
  // Written before Admit publishes the member, read-only after.
  member.host = std::move(join->host);
  member.devices = std::move(join->devices);
  Admit(member);
  Read(member);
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
  // the next commit, which counts the member as catching up, sends it its
  // change set after the snapshot.
  const std::scoped_lock stage_lock(stage_mutex_);
  {
    const std::scoped_lock lock(mutex_);
    auto state = std::make_unique<MemberState>();
    state->role = MemberState::Role::kCatchingUp;
    state->change_sets.sent = 1;
    states_.emplace(member.session, std::move(state));
    members_.insert(joining_.extract(member.session));
    --awaited_joins_;
  }
  changed_.notify_all();
  UMBRA_LOG_INFO(kCluster,
                 "{} joined from {}, with {}, while the run renders: it "
                 "catches up from a snapshot of the stage",
                 member.Describe(), cluster::FormatEndpoint(member.peer),
                 Listed(member.devices));
  // Sent under the stage lock too, which holds up a commit meanwhile. The
  // snapshot's parts view the copy of the stage in place, which the next
  // commit changes; and every change set after it must follow it on the
  // data connection, which Commit's senders, under the same lock, would
  // otherwise race. Building it apart would copy the whole stage once
  // more, and Commit would still wait for its send to order its own.
  internal::WireWriter snapshot;
  stage_->WriteSnapshot(snapshot);
  if (auto sent =
          member.data->SendParts(MessageKind::kChangeSet, snapshot.parts());
      !sent.has_value()) {
    // Its reader finds its connections closed.
    UMBRA_LOG_DEBUG(kCluster, "{}: the snapshot not sent: {}",
                    member.Describe(), sent.error().message());
  }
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

void Workers::Read(Member& member) {
  core::ConfigureThreadFloatingPoint();
  SilenceWatch silence(clock_);
  while (true) {
    const auto received = member.control->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      EndReading(member, received);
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
  MarkClosed(member);
}

void Workers::Lose(const Member& member, std::string_view why) {
  LostPasses passes;
  {
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    // One that left, or closes as the run ends, is no failure; one that
    // reported a failure fails the render already.
    if (run_ == Run::kEnded || state.role == MemberState::Role::kLeft ||
        state.role == MemberState::Role::kLost || state.failure.has_value()) {
      return;
    }
    if (product_ != nullptr && product_->members.contains(member.session) &&
        state.role == MemberState::Role::kRendering) {
      passes = ReturnLost(state);
      product_->returned += passes.returned;
    }
    state.role = MemberState::Role::kLost;
    state.link = MemberState::Link::kClosed;
    state.kept.reset();
    state.outbox.clear();
    AnswerKept();
  }
  changed_.notify_all();
  // Its reader, and a read of its film, find them closed: nothing more of
  // it is taken in.
  member.control->Close();
  member.data->Close();
  FlushBlocks();
  WarnLost(member, why, passes);
}

void Workers::WarnLost(const Member& member, std::string_view why,
                       const LostPasses& passes) {
  UMBRA_LOG_WARNING(kCluster,
                    "{} failed: {}; it renders nothing more of the "
                    "run{}",
                    member.Describe(), why,
                    passes.returned > 0
                        ? std::format(", and {} passes of the product go to "
                                      "the others",
                                      core::FormatCount(passes.returned))
                        : std::string());
  if (passes.lost > 0) {
    UMBRA_LOG_WARNING(kCluster,
                      "{}: {} passes it rendered came after every other "
                      "device had finished the product; it has fewer samples "
                      "than it asks for",
                      member.Describe(), core::FormatCount(passes.lost));
  }
}

Workers::LostPasses Workers::ReturnLost(MemberState& state) {
  // Its blocks, in the order sent: the first `filmed` passes are in its
  // film, merged; the passes it counted after them were in no film that
  // arrived, so they are recalled; those it never counted were held, and
  // return as a leave's do.
  LostPasses passes;
  std::uint64_t start = 0;
  for (device::PassBatch& block : state.blocks) {
    const std::uint64_t end = start + block.size();
    const device::PassBatch counted =
        Slice(block, start, state.filmed, state.counted);
    const std::uint64_t recalled = returns_->Recall(counted);
    passes.returned += recalled;
    passes.lost += counted.size() - recalled;
    const device::PassBatch held = Slice(block, start, state.counted, end);
    returns_->Return(held);
    passes.returned += held.size();
    // What is left of the block is what its film holds of it.
    block = Slice(block, start, 0, state.filmed);
    start = end;
  }
  std::erase_if(state.blocks,
                [](const device::PassBatch& block) { return block.IsEmpty(); });
  return passes;
}

void Workers::MarkClosed(const Member& member) {
  {
    const std::scoped_lock lock(mutex_);
    StateOf(member).link = MemberState::Link::kClosed;
  }
  changed_.notify_all();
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
  internal::WireWriter product;
  std::string failure;
  {
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    state.committed = std::move(committed);
    ++state.change_sets.answered;
    caught_up = CatchUp(member, product);
    if (caught_up == CaughtUp::kFailed && state.failure.has_value()) {
      failure = *state.failure;
    }
  }
  changed_.notify_all();
  if (caught_up == CaughtUp::kFailed) {
    UMBRA_LOG_WARNING(kCluster, "{}: {}; it renders nothing of this run",
                      member.Describe(), failure);
    return;
  }
  if (caught_up == CaughtUp::kNo) {
    return;
  }
  UMBRA_LOG_INFO(
      kCluster, "{} has caught up: it renders from {}", member.Describe(),
      caught_up == CaughtUp::kProductRendering ? "the product rendering"
                                               : "the next product");
  if (caught_up == CaughtUp::kProductRendering) {
    // The product's film is waited for once it is sent: a send that fails
    // fails the render as the member's connections close.
    if (auto sent = internal::SendWritten(*member.control,
                                          MessageKind::kProduct, product);
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "{}: the product not sent: {}",
                      member.Describe(), sent.error().message());
    }
  }
}

Workers::CaughtUp Workers::CatchUp(Member& member, internal::WireWriter& out) {
  MemberState& state = StateOf(member);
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
  if (state.change_sets.answered != state.change_sets.sent) {
    return CaughtUp::kNo;
  }
  state.role = MemberState::Role::kRendering;
  // With the counter spent, no pass is left for it, now or later, and a
  // settled product takes no member more: it starts on the next product
  // instead. Otherwise it takes its blocks as any worker of the product,
  // returned ranges first.
  if (product_ == nullptr || product_->joining == Product::Joining::kClosed ||
      returns_->IsSpent()) {
    return CaughtUp::kNextProduct;
  }
  product_->members.emplace(member.session, &member);
  state.BeginProduct(member.Counters());
  // Written under the lock: the frame parameters are valid while the
  // product is.
  internal::WriteProduct(product_->number, *product_->frame, out);
  return CaughtUp::kProductRendering;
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

void Workers::AnswerRequest(Member& member,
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
      StateOf(member).outbox.push_back(
          {.product = request->product, .block = *block});
    }
    AnswerKept();
  }
  // The passes counted, or the blocks taken, may have spent the counter,
  // and a count of more passes than were handed out fails the member.
  changed_.notify_all();
  FlushBlocks();
}

std::optional<device::PassBatch> Workers::HandBlock(
    const Member& member, const internal::BlockRequest& request) {
  MemberState& state = StateOf(member);
  if (product_ == nullptr || product_->number != request.product ||
      !product_->members.contains(member.session) ||
      state.role != MemberState::Role::kRendering) {
    return device::PassBatch{.first = 0, .end = 0};
  }
  CountTaken(state, request.taken);
  // A request replaces the one kept, if any: the worker asks again when it
  // holds nothing, and one answer serves both.
  state.kept.reset();
  std::optional<device::PassBatch> block = TakeFor(state, request.wanted);
  if (!block.has_value()) {
    state.kept = request;
  }
  return block;
}

std::optional<device::PassBatch> Workers::TakeFor(MemberState& state,
                                                  std::uint32_t wanted) {
  ReturnedPasses& returned = *returns_;
  // A block is a batch of the counter, of the size the worker asks for,
  // or the first passes of a returned range (include/umbra/remote/blocks.h).
  const device::PassBatch block = returned.TakeBlock(std::max(wanted, 1U));
  if (!block.IsEmpty()) {
    state.blocks.push_back(block);
    return block;
  }
  // Spent, the passes stay so: only a block held can come back, and
  // none is.
  if (returned.IsSpent()) {
    return block;
  }
  return std::nullopt;
}

void Workers::CountTaken(MemberState& state, std::uint64_t taken) {
  // A worker that says it took more than it was handed is wrong, and the
  // counter, which only counts passes it holds, must not believe it.
  if (taken > state.Handed()) {
    state.failure = std::format(
        "it says it took {} passes of the product, of {} handed to it", taken,
        state.Handed());
    return;
  }
  // The passes its devices have taken count into the progress as they are
  // reported, each once, and are held no more.
  if (taken > state.counted) {
    returns_->Count(taken - state.counted);
    state.counted = taken;
  }
}

void Workers::AnswerKept() {
  if (product_ == nullptr) {
    return;
  }
  for (const auto& [session, member] : members_) {
    MemberState& state = *states_.at(session);
    if (!state.kept.has_value() ||
        state.role != MemberState::Role::kRendering) {
      continue;
    }
    if (const std::optional<device::PassBatch> block =
            TakeFor(state, state.kept->wanted);
        block.has_value()) {
      state.kept.reset();
      state.outbox.push_back({.product = product_->number, .block = *block});
    }
  }
}

void Workers::FlushBlocks() {
  for (Member* member : WithBlocksToSend()) {
    Flush(*member);
  }
}

std::vector<Workers::Member*> Workers::WithBlocksToSend() {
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
  // Whoever records a block flushes after: the first to take send_mutex
  // sends every block recorded so far, in order, and the others find
  // nothing left, or the blocks recorded after.
  const std::scoped_lock sending(member.send_mutex);
  std::vector<internal::BlockMessage> blocks;
  {
    const std::scoped_lock lock(mutex_);
    blocks.swap(StateOf(member).outbox);
  }
  for (const internal::BlockMessage& block : blocks) {
    SendBlock(member, block);
  }
}

void Workers::SendBlock(const Member& member,
                        const internal::BlockMessage& block) {
  internal::WireWriter out;
  internal::WriteBlock(block, out);
  if (auto sent =
          internal::SendWritten(*member.control, MessageKind::kBlock, out);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "{}: a block not sent: {}", member.Describe(),
                    sent.error().message());
  }
}

void Workers::Leave(Member& member, std::span<const std::byte> payload) {
  const auto leave = internal::ReadLeave(payload);
  if (!leave.has_value()) {
    Fail(member, std::string(leave.error().message()));
    return;
  }
  std::uint64_t returned = 0;
  std::optional<DueFilm> due;
  {
    const std::scoped_lock lock(mutex_);
    due = FilmDue(member, *leave);
    returned = RecordLeave(member, *leave);
    AnswerKept();
  }
  changed_.notify_all();
  FlushBlocks();
  UMBRA_LOG_INFO(kCluster, "{} left the run{}", member.Describe(),
                 returned > 0 ? std::format(", returning {} passes",
                                            core::FormatCount(returned))
                              : std::string());
  // The answer lets it close. A connection closed with bytes unread on
  // its end resets, and a reset drops what the coordinator has not read
  // yet: so the answer goes only once the film its leave counts as
  // rendered is read, which it sent before the leave. What the reset may
  // then drop, the coordinator no longer needs.
  if (due.has_value()) {
    if (auto read = EnsureFilm(member, due->number, due->layout);
        !read.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "{}: its film not read: {}", member.Describe(),
                      read.error().message());
    }
  }
  SendEnd(member);
}

std::optional<Workers::DueFilm> Workers::FilmDue(
    const Member& member, const internal::LeaveMessage& leave) {
  // It sent the film of the passes it took before its leave, when it took
  // any of the product rendering.
  if (product_ == nullptr || leave.product != product_->number ||
      leave.taken == 0 ||
      StateOf(member).role != MemberState::Role::kRendering) {
    return std::nullopt;
  }
  return DueFilm{.number = product_->number, .layout = product_->layout};
}

std::uint64_t Workers::RecordLeave(Member& member,
                                   const internal::LeaveMessage& leave) {
  MemberState& state = StateOf(member);
  const bool rendering = product_ != nullptr &&
                         product_->members.contains(member.session) &&
                         state.role == MemberState::Role::kRendering;
  state.role = MemberState::Role::kLeft;
  state.kept.reset();
  if (!rendering) {
    return 0;
  }
  // Of the passes of its blocks, in the order they went out, the first it
  // took are rendered, in its film, and the rest return: those it lists,
  // and those of blocks on their way when it left, which only the record
  // holds.
  const std::uint64_t taken =
      leave.product == product_->number ? leave.taken : 0;
  CountTaken(state, taken);
  const std::uint64_t returned = ReturnBlocks(state, taken);
  product_->returned += returned;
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

std::uint64_t Workers::ReturnBlocks(MemberState& state, std::uint64_t taken) {
  std::uint64_t skip = taken;
  std::uint64_t returned = 0;
  for (device::PassBatch& block : state.blocks) {
    if (skip >= block.size()) {
      skip -= block.size();
      continue;
    }
    const device::PassBatch rest{
        .first = block.first + static_cast<std::uint32_t>(skip),
        .end = block.end,
    };
    skip = 0;
    returns_->Return(rest);
    returned += rest.size();
    // What is left of the block is what it rendered of it.
    block.end = rest.first;
  }
  // The blocks it rendered stay recorded, those it rendered part of cut:
  // the passes its film holds.
  std::erase_if(state.blocks,
                [](const device::PassBatch& block) { return block.IsEmpty(); });
  return returned;
}

bool Workers::HasLeft(const Member& member) {
  const std::scoped_lock lock(mutex_);
  return StateOf(member).role == MemberState::Role::kLeft;
}

std::vector<Workers::Member*> Workers::Renderers() {
  if (run_ == Run::kBeforeFirstCommit) {
    StartRun();
  }
  std::vector<Member*> renderers;
  for (const auto& [session, member] : members_) {
    if (states_.at(session)->role == MemberState::Role::kRendering) {
      renderers.push_back(member.get());
    }
  }
  return renderers;
}

void Workers::StartRun() {
  if (own_ == OwnDevices::kNone && OpenMembers() == 0 && awaited_joins_ == 0) {
    UMBRA_LOG_INFO(kCluster,
                   "Waiting for a worker to join: the coordinator renders "
                   "on no device of its own");
  }
  // A worker whose join is on its way renders the run too; each such wait
  // ends within kJoinWait.
  while (awaited_joins_ > 0 ||
         (own_ == OwnDevices::kNone && OpenMembers() == 0)) {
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
  Receivers receivers;
  {
    // A member admitted late gets its snapshot before or after this, never
    // during it: before, and it is among those catching up; after, and the
    // snapshot holds this commit.
    const std::scoped_lock stage_lock(stage_mutex_);
    stage_->Apply(changes);
    receivers = OweChangeSet();
    if (receivers.all.empty()) {
      return {};
    }
    internal::WireWriter payload;
    internal::WriteChangeSet(changes, payload);
    SendChangeSet(receivers.all, payload.parts());
  }
  return AwaitCommits(receivers.renderers);
}

Workers::Receivers Workers::OweChangeSet() {
  // One look at the roles, so that a member that catches up meanwhile is
  // counted once, as either.
  const std::scoped_lock lock(mutex_);
  if (run_ == Run::kBeforeFirstCommit) {
    StartRun();
  }
  Receivers receivers;
  std::vector<Member*> catching_up;
  for (const auto& [session, member] : members_) {
    const MemberState& state = *states_.at(session);
    if (state.role == MemberState::Role::kRendering) {
      receivers.renderers.push_back(member.get());
    } else if (state.role == MemberState::Role::kCatchingUp &&
               state.link == MemberState::Link::kOpen) {
      catching_up.push_back(member.get());
    }
  }
  receivers.all = receivers.renderers;
  std::ranges::copy(catching_up, std::back_inserter(receivers.all));
  for (const Member* member : receivers.all) {
    MemberState& state = StateOf(*member);
    ++state.change_sets.sent;
    state.commit_start = member->Counters();
  }
  return receivers;
}

void Workers::SendChangeSet(std::span<Member* const> members,
                            std::span<const std::span<const std::byte>> parts) {
  // Every member at once, from a thread of its own, so that a slow link
  // holds up no other.
  std::vector<std::jthread> senders;
  senders.reserve(members.size());
  for (const Member* member : members) {
    senders.emplace_back([this, member, parts] {
      core::ConfigureThreadFloatingPoint();
      SendChangeSetTo(*member, parts);
    });
  }
  // Joins every sender.
  senders.clear();
}

void Workers::SendChangeSetTo(
    const Member& member, std::span<const std::span<const std::byte>> parts) {
  if (auto sent = member.data->SendParts(MessageKind::kChangeSet, parts);
      !sent.has_value()) {
    Lose(member,
         std::format("the change set not sent: {}", sent.error().message()));
  }
}

std::expected<void, Error> Workers::AwaitCommits(
    std::span<Member* const> members) {
  const std::scoped_lock lock(mutex_);
  for (const Member* member : members) {
    const MemberState& state = StateOf(*member);
    while (state.IsAwaitingAnswer()) {
      changed_.wait(mutex_);
    }
  }
  for (const Member* member : members) {
    if (auto committed = CommitOf(*member); !committed.has_value()) {
      return committed;
    }
  }
  return {};
}

std::expected<void, Error> Workers::CommitOf(const Member& member) {
  const MemberState& state = StateOf(member);
  if (state.role == MemberState::Role::kLeft) {
    return {};
  }
  if (state.failure.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{}: {}", member.Describe(), *state.failure)));
  }
  // One lost renders nothing more, and the render goes on without it; it
  // has no figures of the commit either, as its answer, if any, is dropped.
  if (state.role == MemberState::Role::kLost) {
    return {};
  }
  if (state.change_sets.answered < state.change_sets.sent ||
      !state.committed.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{}: its connections closed during the commit",
                          member.Describe())));
  }
  if (!state.committed->has_value()) {
    return std::unexpected(Naming(member.Describe(), state.committed->error()));
  }
  device::WorkerFigures figures = member.Figures();
  SetNetwork(state.commit_start, member.Counters(), figures);
  figures.work = (*state.committed)->work;
  last_commit_workers_.push_back(std::move(figures));
  return {};
}

void Workers::SendProduct(std::span<Member* const> members,
                          std::uint32_t number,
                          const device::FrameParameters& frame) {
  internal::WireWriter out;
  internal::WriteProduct(number, frame, out);
  const std::span<const std::span<const std::byte>> parts = out.parts();
  for (const Member* member : members) {
    if (HasLeft(*member)) {
      continue;
    }
    if (auto sent = member->control->SendParts(MessageKind::kProduct, parts);
        !sent.has_value()) {
      Lose(*member,
           std::format("the product not sent: {}", sent.error().message()));
    }
  }
}

std::expected<std::vector<Workers::Member*>, Error> Workers::ReceiveFilms(
    std::uint32_t number, const device::FilmLayout& layout) {
  std::vector<std::uint32_t> received;
  while (Member* next = NextFilm(received)) {
    if (auto film = ReceiveFilm(*next, number, layout); !film.has_value()) {
      return std::unexpected(std::move(film.error()));
    }
    received.push_back(next->session);
  }
  // Settled, the product takes no member more: the films received are all
  // of it, from members_ in the order of session ids.
  const std::scoped_lock lock(mutex_);
  std::vector<Member*> members;
  for (const auto& [session, member] : members_) {
    if (std::ranges::contains(received, session)) {
      members.push_back(member.get());
    }
  }
  return members;
}

Workers::Member* UMBRA_NULLABLE
Workers::NextFilm(const std::vector<std::uint32_t>& received) {
  const std::scoped_lock lock(mutex_);
  // One wait for every way the product ends, with no timeout: each change
  // of what it looks at wakes changed_. The counter's last pass is seen
  // through a device of the coordinator's, which wakes it once it has
  // taken from the returned passes; a counter its devices emptied before
  // StartProduct is seen by the first look, which follows ContinueWith.
  while (true) {
    if (Member* pending = PendingFilm(received); pending != nullptr) {
      return pending;
    }
    // Every film is in. A member that still renders may yet return passes,
    // with a leave on its way, and one that catches up may yet join while
    // the passes are not spent; spent, they stay so.
    if (returns_->IsSpent() || !HasWorkerToWaitFor()) {
      product_->joining = Product::Joining::kClosed;
      return nullptr;
    }
    changed_.wait(mutex_);
  }
}

Workers::Member* UMBRA_NULLABLE
Workers::PendingFilm(const std::vector<std::uint32_t>& received) const {
  for (const auto& [session, member] : product_->members) {
    if (!std::ranges::contains(received, session)) {
      return member;
    }
  }
  return nullptr;
}

bool Workers::HasWorkerToWaitFor() const {
  for (const auto& [session, state] : states_) {
    if (state->link != MemberState::Link::kOpen || state->failure.has_value()) {
      continue;
    }
    if (state->role == MemberState::Role::kCatchingUp ||
        (state->role == MemberState::Role::kRendering &&
         product_->members.contains(session))) {
      return true;
    }
  }
  return false;
}

std::optional<Error> Workers::FailureOf(const Member& member) {
  const std::scoped_lock lock(mutex_);
  const MemberState& state = StateOf(member);
  if (!state.failure.has_value()) {
    return std::nullopt;
  }
  return Error(ErrorCode::kUnavailable,
               std::format("{}: {}", member.Describe(), *state.failure));
}

std::expected<void, Error> Workers::ReceiveFilm(
    Member& member, std::uint32_t number, const device::FilmLayout& layout) {
  // Under film_mutex throughout, so that a film read is taken in, or
  // dropped, before anyone reads another.
  const std::scoped_lock reading(member.film_mutex);
  // The reader of its leave may have read the film already.
  if (member.film.product != number) {
    if (auto read = ReadFilm(member, number, layout); !read.has_value()) {
      return read;
    }
  }
  const std::scoped_lock lock(mutex_);
  MemberState& state = StateOf(member);
  // Lost before its film was taken in, its passes have gone back, every
  // one: the film would merge them twice.
  if (state.role == MemberState::Role::kLost) {
    member.film.passes = 0;
    member.film.work = std::chrono::nanoseconds(0);
    member.film.rendering.clear();
    return {};
  }
  const std::uint64_t rendered = member.film.passes;
  state.filmed = rendered;
  if (rendered <= state.counted) {
    return {};
  }
  // A film of more passes than were handed out would have the counter count
  // passes it never held.
  if (rendered > state.Handed()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("{}: its film holds {} passes, of {} handed to it",
                          member.Describe(), rendered, state.Handed())));
  }
  returns_->Count(rendered - state.counted);
  state.counted = rendered;
  return {};
}

std::expected<void, Error> Workers::EnsureFilm(
    Member& member, std::uint32_t number, const device::FilmLayout& layout) {
  const std::scoped_lock reading(member.film_mutex);
  if (member.film.product == number) {
    return {};
  }
  return ReadFilm(member, number, layout);
}

std::expected<void, Error> Workers::ReadFilm(Member& member,
                                             std::uint32_t number,
                                             const device::FilmLayout& layout) {
  // Receive waits kPoll at most, so that a failure the member reports on
  // its control connection ends the wait.
  while (true) {
    if (std::optional<Error> failure = FailureOf(member); failure.has_value()) {
      return std::unexpected(std::move(*failure));
    }
    const auto received = member.data->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      EndWithoutFilm(member);
      return {};
    }
    if (received->status == cluster::ReceiveStatus::kTimedOut) {
      continue;
    }
    const auto film = FilmIn(*received, number, layout);
    if (!film.has_value()) {
      return std::unexpected(Naming(member.Describe(), film.error()));
    }
    if (!film->has_value()) {
      continue;
    }
    member.film.means.resize(static_cast<std::size_t>((*film)->header.floats));
    std::ranges::copy(
        (*film)->means,
        std::as_writable_bytes(std::span(member.film.means)).begin());
    member.film.passes = (*film)->header.passes;
    member.film.work = (*film)->header.work;
    member.film.rendering = (*film)->header.rendering;
    member.film.product = number;
    return {};
  }
}

void Workers::EndWithoutFilm(Member& member) {
  // A worker sends its film before its leave, and closes only once the
  // leave is answered, after its film is read: so one that left with no
  // film of this product in its data connection rendered none of it. One
  // that did not leave has failed.
  if (!HasLeft(member)) {
    Lose(member, "its data connection closed before it left the run");
  }
  member.film.passes = 0;
  member.film.work = std::chrono::nanoseconds(0);
  member.film.rendering.clear();
}

void Workers::EndProduct(std::uint32_t number,
                         const std::expected<void, Error>& rendered) {
  std::uint64_t returned = 0;
  bool spent = false;
  {
    const std::scoped_lock lock(mutex_);
    returned = product_->returned;
    product_.reset();
    // No block can come back now: the coordinator's devices stop waiting.
    returns_->ForgetHeld();
    spent = returns_->IsSpent();
  }
  // A render that failed has said why already.
  if (rendered.has_value() && own_ == OwnDevices::kNone && returned > 0 &&
      !spent) {
    UMBRA_LOG_WARNING(kCluster,
                      "product {}: the workers that left returned passes "
                      "no worker was left to render; it has fewer samples "
                      "than it asks for",
                      number);
  }
}

std::vector<Workers::Member*> Workers::StartProduct(
    std::uint32_t number, const device::FrameParameters& frame,
    const device::FilmLayout& layout, device::PassCounter& passes) {
  // The members that render, and the product they render, in one look: a
  // member that catches up meanwhile joins the product, or is among them.
  const std::scoped_lock lock(mutex_);
  std::vector<Member*> members = Renderers();
  // Before any block is taken, which needs the product: the coordinator's
  // devices go on to the returned passes once the counter has none. The
  // last product's are gone, as its devices are done.
  returns_ = std::make_unique<ReturnedPasses>(passes, mutex_, changed_);
  passes.ContinueWith(*returns_);
  product_ = std::make_unique<Product>(Product{
      .number = number,
      .layout = layout,
      .returned = 0,
      .frame = &frame,
      .members = {},
      .joining = Product::Joining::kOpen,
  });
  for (Member* member : members) {
    product_->members.emplace(member->session, member);
    StateOf(*member).BeginProduct(member->Counters());
  }
  return members;
}

std::expected<void, Error> Workers::Render(const device::FrameParameters& frame,
                                           device::PassCounter& passes,
                                           device::HostFilm& film,
                                           device::BatchLog& /*batches*/) {
  last_render_workers_.clear();
  const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
  if (!layout.has_value()) {
    return {};
  }
  const std::uint32_t number = next_product_++;
  const std::vector<Member*> members =
      StartProduct(number, frame, *layout, passes);
  SendProduct(members, number, frame);
  const auto rendered = ReceiveFilms(number, *layout);
  EndProduct(number,
             rendered.transform([](const std::vector<Member*>& /*films*/) {}));
  if (!rendered.has_value()) {
    return std::unexpected(rendered.error());
  }
  RecordRendered(*rendered);
  return MergeFilms(*rendered, RangesOf(*rendered), *layout, film);
}

void Workers::RecordRendered(std::span<Member* const> members) {
  const std::scoped_lock lock(mutex_);
  for (const Member* member : members) {
    // A worker lost during the product has no figures of it: its film, if
    // one came, was dropped, and its passes went to the others, whose
    // figures count them. One that left counts, with the film it sent.
    if (StateOf(*member).role == MemberState::Role::kLost) {
      continue;
    }
    device::WorkerFigures figures = member->Figures();
    SetNetwork(StateOf(*member).product_start, member->Counters(), figures);
    figures.passes = member->film.passes;
    figures.work = member->film.work;
    figures.rendering = member->film.rendering;
    last_render_workers_.push_back(std::move(figures));
  }
}

device::PassRanges Workers::RangesOf(std::span<Member* const> members) {
  const std::scoped_lock lock(mutex_);
  device::PassRanges ranges;
  for (const Member* member : members) {
    // Its devices take the passes of its blocks in the order the blocks
    // arrived, so its film holds the first passes of its blocks recorded.
    AddFirstPasses(StateOf(*member).blocks, member->film.passes, ranges);
  }
  return ranges;
}

std::expected<void, Error> Workers::MergeFilms(std::span<Member* const> members,
                                               const device::PassRanges& ranges,
                                               const device::FilmLayout& layout,
                                               device::HostFilm& film) {
  std::vector<SessionFilm> films;
  films.reserve(members.size());
  std::uint64_t total = 0;
  for (const Member* member : members) {
    films.push_back({
        .session = member->session,
        .film = {.means = member->film.means, .passes = member->film.passes},
    });
    total += member->film.passes;
  }
  if (total == 0) {
    return {};
  }
  return film.Write(layout.floats, ranges, [&](std::span<float> into) {
    MergeInSessionOrder(films, layout, into);
    return std::expected<void, Error>();
  });
}

}  // namespace umbra::remote
