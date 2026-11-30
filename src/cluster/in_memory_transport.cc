// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the transport in memory moves bytes and opens a worker's Link; what
// it is for is in include/umbra/cluster/in_memory_transport.h.
//
// A connection is two pipes, one each way, each a queue of bytes under a
// lock, shared by the two ends. An end writes to one pipe and reads from
// the other:
// 1. Write appends to its outgoing pipe, unless it is closed.
// 2. ReadSome takes what its incoming pipe holds; when it holds nothing, the
//    stream has ended if the pipe is closed, and is quiet otherwise. It
//    never waits.
// 3. Closing an end closes both pipes. What it had sent stays for the peer
//    to read; what it had not read is dropped.
//
// Connect runs both ends' steps of the handshake in turn, in this thread,
// each step finding what the one before it sent.

#include "umbra/cluster/in_memory_transport.h"

#include <algorithm>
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

#include "handshake.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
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
  // See Connection; every write is flushed at once.
  std::expected<void, Error> Write(std::span<const std::byte> bytes,
                                   Flush /*flush*/) override {
    const std::scoped_lock lock(outgoing_->mutex);
    if (outgoing_->state == PipeState::kClosed) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable, "the connection is closed"));
    }
    outgoing_->bytes.insert(outgoing_->bytes.end(), bytes.begin(), bytes.end());
    return {};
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

// Runs the handshake of `pair` from both ends: the worker sends `hello`, a
// coordinator of `version` answers it with `session`, and the worker checks
// the welcome, giving the session id. A refusal warns about `peer`, as a
// coordinator over TCP does.
std::expected<std::uint32_t, Error> Handshake(ConnectionPair& pair,
                                              const Greeting& hello,
                                              std::uint32_t version,
                                              std::uint32_t session,
                                              const Endpoint& peer) {
  if (auto sent = SendGreeting(*pair.worker, MessageKind::kHello, hello);
      !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  constexpr std::chrono::milliseconds kNow{0};
  if (const auto answered = AwaitHello(*pair.coordinator, version, kNow);
      !answered.has_value()) {
    WarnRefused(peer, answered.error());
  } else {
    const Greeting welcome{
        .version = version,
        .role = hello.role,
        .session = session,
    };
    if (auto sent =
            SendGreeting(*pair.coordinator, MessageKind::kWelcome, welcome);
        !sent.has_value()) {
      return std::unexpected(sent.error());
    }
  }
  return AwaitWelcome(*pair.worker, hello, kNow);
}

}  // namespace

ConnectionPair MakeConnectionPair() {
  const auto there = std::make_shared<Pipe>();
  const auto back = std::make_shared<Pipe>();
  return {
      .worker = std::make_unique<InMemoryConnection>(there, back),
      .coordinator = std::make_unique<InMemoryConnection>(back, there),
  };
}

std::expected<Link, Error> InMemoryNetwork::Connect(
    const Endpoint& coordinator) {
  return ConnectSpeaking(coordinator, kProtocolVersion);
}

std::expected<Link, Error> InMemoryNetwork::ConnectSpeaking(
    const Endpoint& coordinator, std::uint32_t version) {
  const std::scoped_lock lock(mutex_);
  ++workers_;
  const Endpoint peer{.address = {127, 0, 0, 1}, .port = workers_};
  ConnectionPair control = MakeConnectionPair();
  const Greeting control_hello{
      .version = version,
      .role = ConnectionRole::kControl,
      .session = 0,
  };
  const auto session = Handshake(control, control_hello, coordinator_version_,
                                 next_session_, peer);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  ++next_session_;
  ConnectionPair data = MakeConnectionPair();
  const Greeting data_hello{
      .version = version,
      .role = ConnectionRole::kData,
      .session = *session,
  };
  if (auto paired =
          Handshake(data, data_hello, coordinator_version_, *session, peer);
      !paired.has_value()) {
    return std::unexpected(paired.error());
  }
  accepted_.push_back({
      .session = *session,
      .peer = peer,
      .control = std::move(control.coordinator),
      .data = std::move(data.coordinator),
  });
  return Link{
      .session = *session,
      .peer = coordinator,
      .control = std::move(control.worker),
      .data = std::move(data.worker),
  };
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
