// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The transport in memory moves bytes and opens a render node's Link here.
// tests/network/transport/in_memory_transport.h says what the transport is for.
//
// A connection is two pipes, one each way. Each pipe is a queue of bytes
// under a lock, and the two ends share it. An end writes to one pipe and
// reads from the other:
//
// 1. WriteSome appends every byte to the outgoing pipe, unless the pipe is
//    closed. A pipe with a room takes only what fits. When nothing fits,
//    WriteSome waits until the reader takes some bytes or a close.
// 2. ReadSome takes what the incoming pipe holds. When the pipe holds
//    nothing, the stream has ended if the pipe is closed. Otherwise the
//    stream is quiet. ReadSome never waits.
// 3. Closing an end closes both pipes. What the end sent stays for the peer
//    to read. What the end has not read is dropped. A WriteSome that waits
//    wakes, and fails.
//
// Connect runs the steps of both ends' handshake in turn, in one thread.
// Each step finds what the step before it sent. The greetings come first.
// Then come the cluster token's challenge, answer and verdict. The pipe to
// the render node gets its room only after the handshake.

#include "in_memory_transport.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "authentication.h"
#include "handshake.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// The state of a pipe says whether the pipe takes more bytes.
enum class PipeState : std::uint8_t {
  // The writer may append to the pipe.
  kOpen,
  // Either end closed the pipe, so nothing more is appended.
  kClosed,
};

// A pipe holds the bytes that one end has sent and the other has yet to read.
struct Pipe {
  // Guards bytes, read, state and room, which both ends touch.
  std::mutex mutex;
  // The bytes sent. The first `read` of them are already read.
  std::vector<std::byte> bytes UMBRA_GUARDED_BY(mutex);
  // The count of bytes of `bytes` already read.
  std::size_t read UMBRA_GUARDED_BY(mutex) = 0;
  // Whether more bytes may come.
  PipeState state UMBRA_GUARDED_BY(mutex) = PipeState::kOpen;
  // The most bytes the pipe holds unread, or none for no limit.
  std::optional<base::quantity::Bytes> room UMBRA_GUARDED_BY(mutex);
  // Signalled when the reader takes bytes, or the pipe closes. A writer
  // that waits for room waits on it, under `mutex`.
  std::condition_variable_any changed;

  // How many bytes of `wanted` fit in the pipe now. Without a room, they
  // all fit.
  [[nodiscard]] std::size_t Fitting(std::size_t wanted) const
      UMBRA_REQUIRES(mutex) {
    if (!room.has_value()) {
      return wanted;
    }
    const std::size_t held = bytes.size() - read;
    const auto most = static_cast<std::size_t>(room->Value());
    return held >= most ? 0 : std::min(wanted, most - held);
  }
};

// An in-memory connection is one end of a connection in memory.
class InMemoryConnection final : public Connection {
 public:
  // Makes the end that writes to `outgoing` and reads from `incoming`.
  InMemoryConnection(std::shared_ptr<Pipe> outgoing,
                     std::shared_ptr<Pipe> incoming)
      : outgoing_(std::move(outgoing)), incoming_(std::move(incoming)) {}
  InMemoryConnection(const InMemoryConnection&) = delete;
  InMemoryConnection& operator=(const InMemoryConnection&) = delete;
  InMemoryConnection(InMemoryConnection&&) = delete;
  InMemoryConnection& operator=(InMemoryConnection&&) = delete;
  // Closes the end, so that the peer finds the connection closed.
  ~InMemoryConnection() override { ClosePipes(); }

 private:
  // Writes what fits of the bytes, flushed at once, as Connection
  // describes. It waits while nothing fits. Send writes nothing once this
  // end is closed. So a closed pipe here means that either end closed it.
  std::expected<std::size_t, Error> WriteSome(std::span<const std::byte> bytes,
                                              Flush /*flush*/) override {
    Pipe& pipe = *outgoing_;
    const std::scoped_lock lock(pipe.mutex);
    while (pipe.state == PipeState::kOpen && pipe.Fitting(bytes.size()) == 0) {
      pipe.changed.wait(pipe.mutex);
    }
    if (pipe.state == PipeState::kClosed) {
      return std::unexpected(
          Error(ErrorCode::kPeerGone, "the connection is closed"));
    }
    const std::span<const std::byte> fitting =
        bytes.first(pipe.Fitting(bytes.size()));
    pipe.bytes.insert(pipe.bytes.end(), fitting.begin(), fitting.end());
    return fitting.size();
  }

  // Reads what the incoming pipe holds, as Connection describes. It never
  // waits.
  std::expected<Chunk, Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds /*wait*/) override {
    Pipe& pipe = *incoming_;
    const std::scoped_lock lock(pipe.mutex);
    const std::span<const std::byte> held =
        std::span(pipe.bytes).subspan(pipe.read);
    if (held.empty()) {
      const Stream stream =
          pipe.state == PipeState::kClosed ? Stream::kEnded : Stream::kQuiet;
      return Chunk{.stream = stream, .bytes = base::quantity::Bytes()};
    }
    const std::size_t count = std::min(held.size(), into.size());
    std::ranges::copy(held.first(count), into.begin());
    pipe.read += count;
    if (pipe.read == pipe.bytes.size()) {
      pipe.bytes.clear();
      pipe.read = 0;
    }
    pipe.changed.notify_all();
    return Chunk{.stream = Stream::kBytes,
                 .bytes = base::quantity::Bytes(std::uint64_t{count})};
  }

  // Closes both pipes, as Connection describes.
  void Shut() override { ClosePipes(); }

  // Closes both pipes, drops what this end has not read, and wakes a
  // WriteSome that waits on either pipe.
  void ClosePipes() {
    {
      const std::scoped_lock lock(outgoing_->mutex);
      outgoing_->state = PipeState::kClosed;
      outgoing_->changed.notify_all();
    }
    const std::scoped_lock lock(incoming_->mutex);
    incoming_->state = PipeState::kClosed;
    incoming_->bytes.clear();
    incoming_->read = 0;
    incoming_->changed.notify_all();
  }

  // The pipe to the peer, shared with it.
  std::shared_ptr<Pipe> outgoing_;
  // The pipe from the peer, shared with it.
  std::shared_ptr<Pipe> incoming_;
};

// Makes the greeting of an end of `build`, for a connection of `role` and
// the render node `render_node`. A hello names `host`, and a welcome none.
Greeting MakeGreeting(std::uint32_t role,
                      base::identity::RenderNodeId render_node,
                      const base::core::Build& build,
                      base::identity::HostName host = {}) {
  return {
      .role = role,
      .render_node = render_node,
      .build = build,
      .host = std::move(host),
  };
}

// The ends of a handshake in memory hold each end's greeting and cluster
// token.
struct Ends {
  // The render node's hello.
  Greeting hello;
  // The render node's token, if any.
  std::optional<ClusterToken> render_node_token;
  // The coordinator node's welcome, of its build.
  Greeting welcome;
  // The coordinator node's token, if any.
  std::optional<ClusterToken> coordinator_node_token;
};

// Runs the cluster token's exchange of `pair` from both ends, after the
// welcome (include/umbra/network/transport/token.h):
//
// 1. The coordinator node challenges.
// 2. The render node answers.
// 3. The coordinator node judges the answer. It warns about `peer` when it
//    refuses the answer.
// 4. The render node checks the verdict.
std::expected<void, Error> ProveTokens(ConnectionPair& pair, const Ends& ends,
                                       const Greeting& hello,
                                       const Endpoint& peer) {
  constexpr std::chrono::milliseconds kNow{0};
  const auto challenge =
      SendTokenChallenge(*pair.coordinator_node, ends.coordinator_node_token);
  if (!challenge.has_value()) {
    return std::unexpected(challenge.error());
  }
  const auto exchange = AnswerTokenChallenge(*pair.render_node, ends.hello,
                                             ends.render_node_token, kNow);
  // The coordinator node judges the answer even when the render node gave up.
  // So the coordinator node's warning says why, as over TCP.
  if (auto judged = JudgeTokenAnswer(*pair.coordinator_node, *challenge, hello,
                                     ends.coordinator_node_token, kNow);
      !judged.has_value()) {
    WarnRefused(peer, judged.error());
  }
  if (!exchange.has_value()) {
    return std::unexpected(exchange.error());
  }
  return AwaitTokenVerdict(*pair.render_node, *exchange, ends.render_node_token,
                           kNow);
}

// Runs the handshake of `pair` from both ends and gives the render node's
// id. The steps run in the order that two machines take them:
//
// 1. The render node sends its hello.
// 2. The coordinator node answers with its welcome, or refuses the hello.
// 3. The render node checks the answer.
// 4. Both ends prove their tokens (ProveTokens).
//
// A refusal warns about `peer`, as a coordinator node over TCP does.
std::expected<base::identity::RenderNodeId, Error> Handshake(
    ConnectionPair& pair, const Ends& ends, const Endpoint& peer) {
  if (auto sent =
          SendGreeting(*pair.render_node, MessageKind::kHello, ends.hello);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  constexpr std::chrono::milliseconds kNow{0};
  const auto hello =
      AwaitHello(*pair.coordinator_node, ends.welcome.build, kNow);
  if (!hello.has_value()) {
    WarnRefused(peer, hello.error());
    return AwaitWelcome(*pair.render_node, ends.hello, kNow);
  }
  if (auto sent = SendGreeting(*pair.coordinator_node, MessageKind::kWelcome,
                               ends.welcome);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  const auto render_node = AwaitWelcome(*pair.render_node, ends.hello, kNow);
  if (!render_node.has_value()) {
    return std::unexpected(render_node.error());
  }
  if (auto proven = ProveTokens(pair, ends, *hello, peer);
      !proven.has_value()) {
    return std::unexpected(proven.error());
  }
  return render_node;
}

// The two ends of a connection over `there`, from the render node to the
// coordinator node, and `back`, the other way.
ConnectionPair PairOf(const std::shared_ptr<Pipe>& there,
                      const std::shared_ptr<Pipe>& back) {
  return {
      .render_node = std::make_unique<InMemoryConnection>(there, back),
      .coordinator_node = std::make_unique<InMemoryConnection>(back, there),
  };
}

// Makes `pipe` hold at most `room` bytes unread, or lifts its limit when
// `room` is none.
void Limit(Pipe& pipe, std::optional<base::quantity::Bytes> room) {
  const std::scoped_lock lock(pipe.mutex);
  pipe.room = room;
}

}  // namespace

ConnectionPair MakeConnectionPair() {
  return PairOf(std::make_shared<Pipe>(), std::make_shared<Pipe>());
}

std::expected<Link, Error> InMemoryNetwork::Connect(
    const Endpoint& coordinator_node, base::identity::HostName host) {
  return ConnectAs(coordinator_node, base::core::ThisBuild(),
                   coordinator_node_token_, std::move(host));
}

std::expected<Link, Error> InMemoryNetwork::ConnectHolding(
    const Endpoint& coordinator_node,
    const std::optional<ClusterToken>& token) {
  return ConnectAs(coordinator_node, base::core::ThisBuild(), token);
}

std::expected<Link, Error> InMemoryNetwork::ConnectAs(
    const Endpoint& coordinator_node, const base::core::Build& build,
    const std::optional<ClusterToken>& token, base::identity::HostName host) {
  const std::scoped_lock lock(mutex_);
  ++render_nodes_;
  const Endpoint peer{.address = peer_address_,
                      .port = base::identity::Port{render_nodes_}};
  const Greeting hello =
      MakeGreeting(kControlRole, base::identity::kNoRenderNode, build, host);
  const Greeting welcome =
      MakeGreeting(kControlRole, next_render_node_, coordinator_node_build_);
  const auto back = std::make_shared<Pipe>();
  ConnectionPair control = PairOf(std::make_shared<Pipe>(), back);
  const auto render_node =
      Handshake(control,
                {
                    .hello = hello,
                    .render_node_token = token,
                    .welcome = welcome,
                    .coordinator_node_token = coordinator_node_token_,
                },
                peer);
  if (!render_node.has_value()) {
    return std::unexpected(render_node.error());
  }
  Limit(*back, room_);
  next_render_node_ =
      base::identity::RenderNodeId{std::to_underlying(next_render_node_) + 1};
  accepted_.push_back({
      .render_node = *render_node,
      .peer = peer,
      .host = host,
      .control = std::move(control.coordinator_node),
  });
  return Link{
      .render_node = *render_node,
      .peer = coordinator_node,
      .host = std::move(host),
      .control = std::move(control.render_node),
  };
}

void InMemoryNetwork::SetPeerAddress(
    const base::identity::Ipv4Address& address) {
  const std::scoped_lock lock(mutex_);
  peer_address_ = address;
}

void InMemoryNetwork::SetRoom(base::quantity::Bytes room) {
  const std::scoped_lock lock(mutex_);
  room_ = room;
}

void InMemoryNetwork::FailAccept(Error error) {
  const std::scoped_lock lock(mutex_);
  accept_failure_ = std::move(error);
}

std::expected<std::optional<Link>, Error> InMemoryNetwork::Accept(
    std::chrono::milliseconds /*timeout*/) {
  const std::scoped_lock lock(mutex_);
  if (accept_failure_.has_value()) {
    return std::unexpected(*accept_failure_);
  }
  if (accepted_.empty()) {
    return std::nullopt;
  }
  Link link = std::move(accepted_.front());
  accepted_.pop_front();
  return link;
}

}  // namespace umbra::network::transport
