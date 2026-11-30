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
//    the product's frame parameters. The readers answer each request for a
//    block with a batch taken from the counter, under the lock,
//    and count the passes a member says it has taken into the product's
//    progress. Render reads every member's film from its data connection,
//    in the order of session ids, then forgets the product, so a late
//    request gets an empty block, and merges the films in that order into
//    its own.
// 4. The destructor stops both threads, sends every member the end of the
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
  // and only read after, from any thread, but film and passes.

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

  // Its film of the product, and the passes the film averages, written
  // and read by Render's thread alone.
  std::vector<float> film;
  std::uint64_t passes = 0;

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
};

struct Workers::Product {
  // Its number in the run.
  std::uint32_t number = 0;
  // Its counter, which the coordinator's devices take batches from too,
  // and the workers' blocks are cut from; never null.
  device::PassCounter* passes;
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
  return static_cast<std::size_t>(std::ranges::count(
      std::views::values(states_), MemberState::Link::kOpen,
      [](const std::unique_ptr<MemberState>& state) { return state->link; }));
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
  internal::BlockMessage answer{.product = request->product};
  {
    const std::scoped_lock lock(mutex_);
    answer.block = HandBlock(member, *request);
  }
  internal::WireWriter out;
  internal::WriteBlock(answer, out);
  if (auto sent =
          internal::SendWritten(*member.control, MessageKind::kBlock, out);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "{}: a block not sent: {}", member.Describe(),
                    sent.error().message());
  }
}

device::PassBatch Workers::HandBlock(const Member& member,
                                     const internal::BlockRequest& request) {
  MemberState& state = StateOf(member);
  if (product_ == nullptr || product_->number != request.product ||
      state.role != MemberState::Role::kRendering) {
    return {.first = 0, .end = 0};
  }
  // The passes its devices have taken count into the progress as they are
  // reported, each once.
  if (request.taken > state.counted) {
    product_->passes->Count(request.taken - state.counted);
    state.counted = request.taken;
  }
  // A block is a batch of the counter, of the size the worker asks for
  // (include/umbra/remote/blocks.h).
  return product_->passes->Take(std::max(request.wanted, 1U));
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
  return sent;
}

std::expected<void, Error> Workers::AwaitCommits(
    std::span<Member* const> members) {
  const std::scoped_lock lock(mutex_);
  for (const Member* member : members) {
    const MemberState& state = StateOf(*member);
    while (!state.committed.has_value() && !state.failure.has_value() &&
           state.link == MemberState::Link::kOpen) {
      changed_.wait(mutex_);
    }
  }
  for (const Member* member : members) {
    const MemberState& state = StateOf(*member);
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
    if (auto sent = member->control->SendParts(MessageKind::kProduct, parts);
        !sent.has_value()) {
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
  while (true) {
    if (std::optional<Error> failure = FailureOf(member); failure.has_value()) {
      return std::unexpected(std::move(*failure));
    }
    const auto received = member.data->Receive(kPoll);
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("{}: its connections closed during the render",
                            member.Describe())));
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
    member.film.resize(static_cast<std::size_t>((*film)->header.floats));
    std::ranges::copy((*film)->means,
                      std::as_writable_bytes(std::span(member.film)).begin());
    member.passes = (*film)->header.passes;
    const std::scoped_lock lock(mutex_);
    MemberState& state = StateOf(member);
    if (member.passes > state.counted) {
      passes.Count(member.passes - state.counted);
      state.counted = member.passes;
    }
    return {};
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
    product_ =
        std::make_unique<Product>(Product{.number = number, .passes = &passes});
    for (Member* member : members) {
      StateOf(*member).counted = 0;
      member->passes = 0;
    }
  }
  auto rendered = SendProduct(members, number, frame);
  if (rendered.has_value()) {
    rendered = ReceiveFilms(members, number, *layout, passes);
  }
  {
    const std::scoped_lock lock(mutex_);
    product_.reset();
  }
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
        .film = {.means = member->film, .passes = member->passes},
    });
    total += member->passes;
    UMBRA_LOG_DEBUG(kDevice, "render {}: {} passes", member->Describe(),
                    core::FormatCount(member->passes));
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
