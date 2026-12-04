// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the transport in memory moves bytes and opens a render node's Link; what
// it is for is in include/umbra/cluster/in_memory_transport.h.
//
// A connection is two pipes, one each way, each a queue of bytes under a
// lock, shared by the two ends. An end writes to one pipe and reads from
// the other:
// 1. WriteSome appends every byte to its outgoing pipe, unless it is closed.
// 2. ReadSome takes what its incoming pipe holds; when it holds nothing, the
//    stream has ended if the pipe is closed, and is quiet otherwise. It
//    never waits.
// 3. Closing an end closes both pipes. What it had sent stays for the peer
//    to read; what it had not read is dropped.
//
// Connect runs both ends' steps of the handshake in turn, in this thread,
// each step finding what the one before it sent, the cluster token's
// challenge, answer and verdict after the greetings.

#include "umbra/cluster/in_memory_transport.h"

#include <algorithm>
#include <array>
#include <chrono>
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
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/token.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;

// Whether a pipe takes more bytes.
enum class PipeState : std::uint8_t {
  // Its writer may append to it.
  kOpen,
  // Either end closed it: nothing more is appended.
  kClosed,
};

// The bytes one end has sent and the other has yet to read.
struct Pipe {
  // Guards bytes, read and state, which both ends touch.
  std::mutex mutex;
  // The bytes sent; the first `read` of them have been read.
  std::vector<std::byte> bytes UMBRA_GUARDED_BY(mutex);
  // How many bytes of `bytes` have been read.
  std::size_t read UMBRA_GUARDED_BY(mutex) = 0;
  // Whether more bytes may come.
  PipeState state UMBRA_GUARDED_BY(mutex) = PipeState::kOpen;
};

// One end of a connection in memory.
class InMemoryConnection final : public Connection {
 public:
  // The end that writes to `outgoing` and reads from `incoming`.
  InMemoryConnection(std::shared_ptr<Pipe> outgoing,
                     std::shared_ptr<Pipe> incoming)
      : outgoing_(std::move(outgoing)), incoming_(std::move(incoming)) {}
  InMemoryConnection(const InMemoryConnection&) = delete;
  InMemoryConnection& operator=(const InMemoryConnection&) = delete;
  InMemoryConnection(InMemoryConnection&&) = delete;
  InMemoryConnection& operator=(InMemoryConnection&&) = delete;
  // Closes the end, so that its peer finds the connection closed.
  ~InMemoryConnection() override { ClosePipes(); }

 private:
  // See Connection; it writes every byte, flushed at once.
  std::expected<std::size_t, Error> WriteSome(std::span<const std::byte> bytes,
                                              Flush /*flush*/) override {
    const std::scoped_lock lock(outgoing_->mutex);
    if (outgoing_->state == PipeState::kClosed) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable, "the connection is closed"));
    }
    outgoing_->bytes.insert(outgoing_->bytes.end(), bytes.begin(), bytes.end());
    return bytes.size();
  }

  // See Connection; it never waits.
  std::expected<Chunk, Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds /*wait*/) override {
    Pipe& pipe = *incoming_;
    const std::scoped_lock lock(pipe.mutex);
    const std::span<const std::byte> held =
        std::span(pipe.bytes).subspan(pipe.read);
    if (held.empty()) {
      const Stream stream =
          pipe.state == PipeState::kClosed ? Stream::kEnded : Stream::kQuiet;
      return Chunk{.stream = stream, .bytes = 0};
    }
    const std::size_t count = std::min(held.size(), into.size());
    std::ranges::copy(held.first(count), into.begin());
    pipe.read += count;
    if (pipe.read == pipe.bytes.size()) {
      pipe.bytes.clear();
      pipe.read = 0;
    }
    return Chunk{.stream = Stream::kBytes, .bytes = count};
  }

  // See Connection.
  void Shut() override { ClosePipes(); }

  // Closes both pipes, dropping what this end has not read.
  void ClosePipes() {
    {
      const std::scoped_lock lock(outgoing_->mutex);
      outgoing_->state = PipeState::kClosed;
    }
    const std::scoped_lock lock(incoming_->mutex);
    incoming_->state = PipeState::kClosed;
    incoming_->bytes.clear();
    incoming_->read = 0;
  }

  // The pipe to the peer, shared with it.
  std::shared_ptr<Pipe> outgoing_;
  // The pipe from the peer, shared with it.
  std::shared_ptr<Pipe> incoming_;
};

// The greeting of an end of protocol `version` and of `build`, for a
// connection of `role` and of `session`.
Greeting MakeGreeting(std::uint32_t version, ConnectionRole role,
                      std::uint32_t session, const Build& build) {
  return {
      .version = version,
      .role = role,
      .session = session,
      .build = build,
  };
}

// The two ends of a handshake in memory: each one's greeting and cluster
// token.
struct Ends {
  // The render node's hello.
  Greeting hello;
  // The render node's token, if any.
  std::optional<ClusterToken> render_node_token;
  // The coordinator's welcome, of its version and build.
  Greeting welcome;
  // The coordinator's token, if any.
  std::optional<ClusterToken> coordinator_token;
};

// Runs the cluster token's exchange of `pair` from both ends, after the
// welcome: the coordinator challenges, the render node answers, the
// coordinator judges the answer, warning about `peer` when it refuses it,
// and the render node checks the verdict (include/umbra/cluster/token.h).
std::expected<void, Error> ProveTokens(ConnectionPair& pair, const Ends& ends,
                                       const Greeting& hello,
                                       const Endpoint& peer) {
  constexpr std::chrono::milliseconds kNow{0};
  const auto challenge =
      SendTokenChallenge(*pair.coordinator, ends.coordinator_token);
  if (!challenge.has_value()) {
    return std::unexpected(challenge.error());
  }
  const auto exchange = AnswerTokenChallenge(*pair.render_node, ends.hello,
                                             ends.render_node_token, kNow);
  // The coordinator judges the answer even when the render node has given
  // up, so that its warning says why, as over TCP.
  if (auto judged = JudgeTokenAnswer(*pair.coordinator, *challenge, hello,
                                     ends.coordinator_token, kNow);
      !judged.has_value()) {
    WarnRefused(peer, judged.error());
  }
  if (!exchange.has_value()) {
    return std::unexpected(exchange.error());
  }
  return AwaitTokenVerdict(*pair.render_node, *exchange, ends.render_node_token,
                           kNow);
}

// Runs the handshake of `pair` from both ends, each step in the order the
// two machines would take it: the render node sends its hello, the
// coordinator answers it with its welcome, or refuses it, and the render
// node checks the answer; then both prove their tokens (ProveTokens).
// Gives the session id. A refusal warns about `peer`, as a coordinator over
// TCP does.
std::expected<std::uint32_t, Error> Handshake(ConnectionPair& pair,
                                              const Ends& ends,
                                              const Endpoint& peer) {
  if (auto sent =
          SendGreeting(*pair.render_node, MessageKind::kHello, ends.hello);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  constexpr std::chrono::milliseconds kNow{0};
  const auto hello = AwaitHello(*pair.coordinator, ends.welcome.version,
                                ends.welcome.build, kNow);
  if (!hello.has_value()) {
    WarnRefused(peer, hello.error());
    return AwaitWelcome(*pair.render_node, ends.hello, kNow);
  }
  if (auto sent =
          SendGreeting(*pair.coordinator, MessageKind::kWelcome, ends.welcome);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  const auto session = AwaitWelcome(*pair.render_node, ends.hello, kNow);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  if (auto proven = ProveTokens(pair, ends, *hello, peer);
      !proven.has_value()) {
    return std::unexpected(proven.error());
  }
  return session;
}

}  // namespace

ConnectionPair MakeConnectionPair() {
  const auto there = std::make_shared<Pipe>();
  const auto back = std::make_shared<Pipe>();
  return {
      .render_node = std::make_unique<InMemoryConnection>(there, back),
      .coordinator = std::make_unique<InMemoryConnection>(back, there),
  };
}

std::expected<Link, Error> InMemoryNetwork::Connect(
    const Endpoint& coordinator) {
  return ConnectSpeaking(coordinator, kProtocolVersion, ThisBuild(),
                         coordinator_token_);
}

std::expected<Link, Error> InMemoryNetwork::ConnectHolding(
    const Endpoint& coordinator, const std::optional<ClusterToken>& token) {
  return ConnectSpeaking(coordinator, kProtocolVersion, ThisBuild(), token);
}

std::expected<Link, Error> InMemoryNetwork::ConnectSpeaking(
    const Endpoint& coordinator, std::uint32_t version, const Build& build,
    const std::optional<ClusterToken>& token) {
  const std::scoped_lock lock(mutex_);
  ++render_nodes_;
  const Endpoint peer{.address = peer_address_, .port = render_nodes_};
  const Greeting hello =
      MakeGreeting(version, ConnectionRole::kControl, 0, build);
  const Greeting welcome =
      MakeGreeting(coordinator_version_, ConnectionRole::kControl,
                   next_session_, coordinator_build_);
  ConnectionPair control = MakeConnectionPair();
  const auto session = Handshake(control,
                                 {
                                     .hello = hello,
                                     .render_node_token = token,
                                     .welcome = welcome,
                                     .coordinator_token = coordinator_token_,
                                 },
                                 peer);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  ++next_session_;
  accepted_.push_back({
      .session = *session,
      .peer = peer,
      .control = std::move(control.coordinator),
  });
  return Link{
      .session = *session,
      .peer = coordinator,
      .control = std::move(control.render_node),
  };
}

void InMemoryNetwork::SetPeerAddress(
    const std::array<std::uint8_t, 4>& address) {
  const std::scoped_lock lock(mutex_);
  peer_address_ = address;
}

std::expected<std::optional<Link>, Error> InMemoryNetwork::Accept(
    std::chrono::milliseconds /*timeout*/) {
  const std::scoped_lock lock(mutex_);
  if (accepted_.empty()) {
    return std::nullopt;
  }
  Link link = std::move(accepted_.front());
  accepted_.pop_front();
  return link;
}

}  // namespace umbra::cluster
