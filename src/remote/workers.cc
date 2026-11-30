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
// 2. Commit takes the members that render; at the first commit, every
//    member still connected, after waiting for the joins on their way, and
//    for one when the coordinator has no device of its own. It writes the
//    change set once, as parts that view the host copies, sends them to every
//    member at once, each from a thread of its own, and waits until every
//    reader has seen the member's answer.
// 3. Render records the product and its counter, then sends every member
//    the product's frame parameters. The readers count the passes a member
//    says it has taken into the product's progress, and answer each request
//    for a block, under the lock, with a block taken from the counter,
//    returned ranges first, which they record in the member's state and
//    its outbox. Once the lock is released, they send the outbox under the
//    member's send lock, so that the member receives its blocks in the
//    order recorded and no thread waits on a socket under the lock. A
//    request the counter has no pass for
//    is kept, unless the counter is spent, when an empty block answers it;
//    whenever a request or a leave may have changed that, every request
//    kept that can now be answered is. Render reads every member's film
//    from its data connection, in the order of session ids, waits until no
//    leave on its way can still return passes, then forgets the product,
//    so a late request gets an empty block, and merges the films in that
//    order into its own. However it ends, it has the counter hold no block
//    any more, so that no device of the coordinator waits for one.
// 4. A leave makes the member one that left. Of the blocks recorded for
//    it, the first passes, as many as it says it took, are counted as
//    rendered, and the rest return to the counter. The leave is answered
//    with the end of the run, after which the member closes, once the film
//    it sent before the leave is read: by its reader, unless Render read
//    it first, each under the member's film lock. Its close may then reset
//    the connection, but drops nothing still to be read. A member that
//    left is no failure when its connections close, its film is of no pass
//    when none came, and the commits, products and films after skip it.
// 5. The destructor stops both threads, sends every member the end of the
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
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/remote/films.h"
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
    // Joined after the first commit. It renders nothing of the run, since
    // it holds none of the render data the change sets before built: were
    // it to render, the next change set would update prims it never held.
    kIdle,
    // It left the run cleanly: it renders nothing more of it, and its
    // connections closing is no failure.
    kLeft,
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
  // Its answer to the commit in flight, until the next commit.
  std::optional<std::expected<internal::CommittedMessage, Error>> committed;
  // What it said failed, if it did.
  std::optional<std::string> failure;
  // The passes of the product it has counted into the progress.
  std::uint64_t counted = 0;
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
};

struct Workers::Product {
  // Its number in the run.
  std::uint32_t number = 0;
  // Its counter, which the coordinator's devices take batches from too,
  // and the workers' blocks are cut from; never null.
  device::PassCounter* passes;
  // How its films are laid out.
  device::FilmLayout layout;
  // The passes that workers which left returned to the counter.
  std::uint64_t returned = 0;
};

struct Workers::DueFilm {
  // The product it is of.
  std::uint32_t number = 0;
  // How it is laid out.
  device::FilmLayout layout;
};

std::unique_ptr<Workers> Workers::Start(cluster::Listener& listener,
                                        OwnDevices own) {
  auto workers = std::make_unique<Workers>(listener, own);
  workers->accepting_ =
      std::jthread([raw = workers.get()](const std::stop_token& stop) {
        raw->Accept(stop);
      });
  workers->beating_ =
      std::jthread([raw = workers.get()](const std::stop_token& stop) {
        internal::SendHeartbeats(stop, [raw] { return raw->OpenControls(); });
      });
  return workers;
}

Workers::Workers(cluster::Listener& listener, OwnDevices own)
    : listener_(&listener), own_(own) {}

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
  MemberState::Role role = MemberState::Role::kReady;
  {
    const std::scoped_lock lock(mutex_);
    if (run_ != Run::kBeforeFirstCommit) {
      role = MemberState::Role::kIdle;
    }
    states_.emplace(member.session, std::make_unique<MemberState>(MemberState{
                                        .role = role,
                                        .link = MemberState::Link::kOpen,
                                        .committed = std::nullopt,
                                        .failure = std::nullopt,
                                        .counted = 0,
                                        .blocks = {},
                                        .kept = std::nullopt,
                                        .outbox = {},
                                    }));
    members_.insert(joining_.extract(member.session));
    --awaited_joins_;
  }
  changed_.notify_all();
  UMBRA_LOG_INFO(kCluster, "{} joined from {}, with {}{}", member.Describe(),
                 cluster::FormatEndpoint(member.peer), Listed(member.devices),
                 role == MemberState::Role::kIdle
                     ? ", after the run's first commit: it renders nothing "
                       "of this run"
                     : "");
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
  while (true) {
    const auto received = member.control->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      MarkClosed(member);
      UMBRA_LOG_DEBUG(kCluster, "{}: its connections closed{}",
                      member.Describe(),
                      received.has_value()
                          ? std::string()
                          : std::format(": {}", received.error().message()));
      return;
    }
    if (received->status == cluster::ReceiveStatus::kMessage) {
      Handle(member, *received);
    }
  }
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
    const Member& member,
    std::expected<internal::CommittedMessage, Error> committed) {
  {
    const std::scoped_lock lock(mutex_);
    StateOf(member).committed = std::move(committed);
  }
  changed_.notify_all();
}

void Workers::Fail(const Member& member, std::string failure) {
  {
    const std::scoped_lock lock(mutex_);
    StateOf(member).failure = std::move(failure);
  }
  changed_.notify_all();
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
  // A count of passes taken that is more than were handed out fails the
  // member.
  changed_.notify_all();
  FlushBlocks();
}

std::optional<device::PassBatch> Workers::HandBlock(
    const Member& member, const internal::BlockRequest& request) {
  MemberState& state = StateOf(member);
  if (product_ == nullptr || product_->number != request.product ||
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
  device::PassCounter& passes = *product_->passes;
  // A block is a batch of the counter, of the size the worker asks for,
  // or the first passes of a returned range (include/umbra/remote/blocks.h).
  const device::PassBatch block = passes.TakeBlock(std::max(wanted, 1U));
  if (!block.IsEmpty()) {
    state.blocks.push_back(block);
    return block;
  }
  // Spent, the counter stays so: only a block held can come back, and
  // none is.
  if (passes.IsSpent()) {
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
    product_->passes->Count(taken - state.counted);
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
  const bool rendering =
      state.role == MemberState::Role::kRendering && product_ != nullptr;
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
  for (const device::PassBatch& block : state.blocks) {
    if (skip >= block.size()) {
      skip -= block.size();
      continue;
    }
    const device::PassBatch rest{
        .first = block.first + static_cast<std::uint32_t>(skip),
        .end = block.end,
    };
    skip = 0;
    product_->passes->Return(rest);
    returned += rest.size();
  }
  state.blocks.clear();
  return returned;
}

bool Workers::HasLeft(const Member& member) {
  const std::scoped_lock lock(mutex_);
  return StateOf(member).role == MemberState::Role::kLeft;
}

void Workers::AwaitLeftOrClosed(const Member& member) {
  const std::scoped_lock lock(mutex_);
  const MemberState& state = StateOf(member);
  // The control connection carries the leave before it closes, so a
  // member whose control connection has closed has left, or never will.
  while (state.role != MemberState::Role::kLeft &&
         state.link == MemberState::Link::kOpen) {
    changed_.wait(mutex_);
  }
}

bool Workers::HasLeftAfterWaiting(const Member& member) {
  AwaitLeftOrClosed(member);
  return HasLeft(member);
}

void Workers::AwaitSettled(std::span<Member* const> members,
                           device::PassCounter& passes) {
  const std::scoped_lock lock(mutex_);
  // Every film is in, so a member that still renders and may return
  // passes is one whose leave is on its way: it sent its film before it.
  const auto may_return = [this, &members] UMBRA_REQUIRES(mutex_) {
    return std::ranges::any_of(
        members, [this](const Member* member) UMBRA_REQUIRES(mutex_) {
          const MemberState& state = StateOf(*member);
          return state.role == MemberState::Role::kRendering &&
                 state.link == MemberState::Link::kOpen &&
                 !state.failure.has_value();
        });
  };
  while (!passes.IsSpent() && may_return()) {
    changed_.wait(mutex_);
  }
}

std::vector<Workers::Member*> Workers::Renderers() {
  const std::scoped_lock lock(mutex_);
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
  const std::vector<Member*> members = Renderers();
  if (members.empty()) {
    return {};
  }
  {
    const std::scoped_lock lock(mutex_);
    for (const Member* member : members) {
      StateOf(*member).committed.reset();
    }
  }
  internal::WireWriter payload;
  internal::WriteChangeSet(changes, payload);
  const std::vector<std::expected<void, Error>> sent =
      SendChangeSet(members, payload.parts());
  for (const auto& [member, result] : std::views::zip(members, sent)) {
    if (!result.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("{}: the change set not sent: {}",
                            member->Describe(), result.error().message())));
    }
  }
  return AwaitCommits(members);
}

std::vector<std::expected<void, Error>> Workers::SendChangeSet(
    std::span<Member* const> members,
    std::span<const std::span<const std::byte>> parts) {
  // Every member at once, from a thread of its own, so that a slow link
  // holds up no other.
  std::vector<std::expected<void, Error>> sent(members.size());
  std::vector<std::jthread> senders;
  senders.reserve(members.size());
  for (const auto& [member, result] : std::views::zip(members, sent)) {
    senders.emplace_back([member, &result, parts] {
      core::ConfigureThreadFloatingPoint();
      result = member->data->SendParts(MessageKind::kChangeSet, parts);
    });
  }
  // Joins every sender.
  senders.clear();
  for (const auto& [member, result] : std::views::zip(members, sent)) {
    if (!result.has_value() && HasLeftAfterWaiting(*member)) {
      result = {};
    }
  }
  return sent;
}

std::expected<void, Error> Workers::AwaitCommits(
    std::span<Member* const> members) {
  const std::scoped_lock lock(mutex_);
  for (const Member* member : members) {
    const MemberState& state = StateOf(*member);
    while (!state.committed.has_value() && !state.failure.has_value() &&
           state.link == MemberState::Link::kOpen &&
           state.role != MemberState::Role::kLeft) {
      changed_.wait(mutex_);
    }
  }
  for (const Member* member : members) {
    const MemberState& state = StateOf(*member);
    if (state.role == MemberState::Role::kLeft) {
      continue;
    }
    if (state.failure.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("{}: {}", member->Describe(), *state.failure)));
    }
    if (!state.committed.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("{}: its connections closed during the commit",
                            member->Describe())));
    }
    if (!state.committed->has_value()) {
      return std::unexpected(
          Naming(member->Describe(), state.committed->error()));
    }
    UMBRA_LOG_DEBUG(kDevice, "commit {}: {} held, worker {}",
                    member->Describe(),
                    core::FormatBytes((*state.committed)->held_bytes),
                    core::FormatDuration((*state.committed)->work));
  }
  return {};
}

std::expected<void, Error> Workers::SendProduct(
    std::span<Member* const> members, std::uint32_t number,
    const device::FrameParameters& frame) {
  internal::WireWriter out;
  internal::WriteProduct(number, frame, out);
  const std::span<const std::span<const std::byte>> parts = out.parts();
  for (const Member* member : members) {
    if (HasLeft(*member)) {
      continue;
    }
    if (auto sent = member->control->SendParts(MessageKind::kProduct, parts);
        !sent.has_value() && !HasLeftAfterWaiting(*member)) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("{}: the product not sent: {}", member->Describe(),
                            sent.error().message())));
    }
  }
  return {};
}

std::expected<void, Error> Workers::ReceiveFilms(
    std::span<Member* const> members, std::uint32_t number,
    const device::FilmLayout& layout, device::PassCounter& passes) {
  for (Member* member : members) {
    if (auto received = ReceiveFilm(*member, number, layout, passes);
        !received.has_value()) {
      return received;
    }
  }
  return {};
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
    Member& member, std::uint32_t number, const device::FilmLayout& layout,
    device::PassCounter& passes) {
  // The reader of its leave may have read the film already.
  if (auto read = EnsureFilm(member, number, layout); !read.has_value()) {
    return read;
  }
  const std::scoped_lock lock(mutex_);
  MemberState& state = StateOf(member);
  const std::uint64_t rendered = member.film.passes;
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
  passes.Count(rendered - state.counted);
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
      return EndWithoutFilm(member);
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
    member.film.product = number;
    return {};
  }
}

std::expected<void, Error> Workers::EndWithoutFilm(Member& member) {
  // A worker sends its film before its leave, so one that left with no film
  // of this product in its data connection rendered none of it.
  if (HasLeftAfterWaiting(member)) {
    member.film.passes = 0;
    return {};
  }
  return std::unexpected(
      Error(ErrorCode::kUnavailable,
            std::format("{}: its connections closed during the render",
                        member.Describe())));
}

void Workers::EndProduct(std::uint32_t number, device::PassCounter& passes,
                         const std::expected<void, Error>& rendered) {
  std::uint64_t returned = 0;
  {
    const std::scoped_lock lock(mutex_);
    returned = product_->returned;
    product_.reset();
  }
  // No block can come back now: the coordinator's devices stop waiting.
  passes.ForgetHeld();
  // A render that failed has said why already.
  if (rendered.has_value() && own_ == OwnDevices::kNone && returned > 0 &&
      !passes.IsSpent()) {
    UMBRA_LOG_WARNING(kCluster,
                      "product {}: the workers that left returned passes "
                      "no worker was left to render; it has fewer samples "
                      "than it asks for",
                      number);
  }
}

std::expected<void, Error> Workers::Render(const device::FrameParameters& frame,
                                           device::PassCounter& passes,
                                           device::HostFilm& film,
                                           device::BatchLog& /*batches*/) {
  const std::vector<Member*> members = Renderers();
  const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
  if (members.empty() || !layout.has_value()) {
    return {};
  }
  const std::uint32_t number = next_product_++;
  {
    const std::scoped_lock lock(mutex_);
    product_ = std::make_unique<Product>(Product{
        .number = number,
        .passes = &passes,
        .layout = *layout,
        .returned = 0,
    });
    for (const Member* member : members) {
      MemberState& state = StateOf(*member);
      state.counted = 0;
      state.blocks.clear();
      state.kept.reset();
      state.outbox.clear();
    }
  }
  auto rendered = SendProduct(members, number, frame);
  if (rendered.has_value()) {
    rendered = ReceiveFilms(members, number, *layout, passes);
  }
  if (rendered.has_value()) {
    AwaitSettled(members, passes);
  }
  EndProduct(number, passes, rendered);
  if (!rendered.has_value()) {
    return rendered;
  }
  return MergeFilms(members, *layout, film);
}

std::expected<void, Error> Workers::MergeFilms(std::span<Member* const> members,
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
    UMBRA_LOG_DEBUG(kDevice, "render {}: {} passes", member->Describe(),
                    core::FormatCount(member->film.passes));
  }
  if (total == 0) {
    return {};
  }
  return film.Write(layout.floats, total, [&](std::span<float> into) {
    MergeInSessionOrder(films, layout, into);
    return std::expected<void, Error>();
  });
}

}  // namespace umbra::remote
