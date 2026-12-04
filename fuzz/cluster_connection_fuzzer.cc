// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the framing and the handshake of the connections
// between a coordinator and its render nodes (include/umbra/cluster/frame.h,
// include/umbra/cluster/transport.h). Its input is a stream of bytes from a
// peer nobody vouches for: a coordinator accepts any machine that connects,
// and a render node reads whatever answers at its coordinator's address. See
// fuzz/fuzz.h for fuzzing.
//
// The stream is read as each end reads it, through a connection in memory
// (fuzz/replay_connection.h): by a coordinator, which waits for a
// hello and the answer to its challenge of the cluster token, then reads
// every message after them, and by a render node, which waits for the
// welcome to its hello, the challenge and the verdict
// (include/umbra/cluster/token.h). On any stream:
// - the handshake gives a greeting that passes its checks or fails with
//   kUnavailable, or with kFailedPrecondition for another version or
//   build: the coordinator's hello is of its version, its build and a
//   role, and encodes back into the bytes it came from; the render node's
//   session is not 0;
// - the token's challenge, answer and verdict each decode or fail with
//   kUnavailable, and each that decodes encodes back into the bytes it came
//   from; the proofs are not checked, since the parsers are the target;
// - every message Receive gives has a kind and a payload within the kind's
//   MaxPayload, and its header, encoded again, is the 12 bytes that framed
//   it in the stream;
// - a Receive that fails fails with kUnavailable or kOutOfRange.
//
// 1. Read the stream as a coordinator: the hello, the answer, then the
//    messages after them until the stream ends or a frame is refused.
// 2. Read it as a render node: the welcome, the challenge, the verdict.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include "fuzz.h"
#include "handshake.h"
#include "replay_connection.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/frame.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"

namespace umbra::fuzz {
namespace {

using cluster::ConnectionRole;
using cluster::Greeting;
using cluster::MessageKind;
using cluster::ReceiveStatus;
using core::ErrorCode;

// The timeout of every wait: a connection in memory never waits.
constexpr std::chrono::milliseconds kNow{0};

// Whether `code` is a failed handshake's: kFailedPrecondition for a peer
// of another version or build, kUnavailable for any other failure.
bool IsHandshakeFailure(ErrorCode code) {
  return code == ErrorCode::kUnavailable ||
         code == ErrorCode::kFailedPrecondition;
}

// Checks that `decoded`, read from `stream` by `connection` and sent again
// with `send`, encodes back into the bytes it was read from, or that it
// failed with kUnavailable, saying so as `what`. Gives whether it decoded.
template <typename T, typename Send>
bool CheckTokenMessage(ReplayConnection& connection,
                       std::span<const std::byte> stream, std::size_t start,
                       const std::expected<T, core::Error>& decoded, Send send,
                       const char* what) {
  if (!decoded.has_value()) {
    Require(decoded.error().code() == ErrorCode::kUnavailable, what);
    return false;
  }
  const std::size_t end = connection.consumed();
  const std::size_t before = connection.sent().size();
  Require(send(connection, *decoded).has_value(),
          "a decoded message of the token can be sent back");
  Require(std::ranges::equal(connection.sent().subspan(before),
                             stream.subspan(start, end - start)),
          "a decoded message of the token encodes back into its bytes");
  return true;
}

// Checks the messages of `connection` after the handshake, until the
// stream, `stream`, ends or a frame is refused.
void ReadMessages(ReplayConnection& connection,
                  std::span<const std::byte> stream) {
  while (true) {
    const auto received = connection.Receive(kNow);
    if (!received.has_value()) {
      const ErrorCode code = received.error().code();
      Require(code == ErrorCode::kUnavailable || code == ErrorCode::kOutOfRange,
              "a Receive fails with kUnavailable or kOutOfRange");
      return;
    }
    if (received->status != ReceiveStatus::kMessage) {
      Require(received->status == ReceiveStatus::kClosed,
              "a stream that ends between messages closes the connection");
      return;
    }
    const std::size_t length = received->payload.size();
    const auto limit = cluster::MaxPayload(received->kind);
    Require(limit.has_value() && length <= *limit,
            "a message's payload is within its kind's MaxPayload");
    // The message ends where the stream was read up to; its header lies
    // just before its payload.
    const std::size_t end = connection.consumed();
    Require(end >= length + cluster::kFrameHeaderBytes,
            "a message lies within the stream read so far");
    const auto header = stream.subspan(
        end - length - cluster::kFrameHeaderBytes, cluster::kFrameHeaderBytes);
    Require(std::ranges::equal(
                cluster::EncodeFrameHeader(received->kind, length), header),
            "a frame's header encodes back into its bytes");
  }
}

// Reads `stream` as a coordinator: its hello, then the messages after it.
void ReadAsCoordinator(std::span<const std::byte> stream) {
  ReplayConnection connection(stream);
  const auto hello = cluster::AwaitHello(connection, cluster::kProtocolVersion,
                                         RecordedBuild(), kNow);
  if (!hello.has_value()) {
    Require(IsHandshakeFailure(hello.error().code()),
            "a refused hello fails with kUnavailable or kFailedPrecondition");
    return;
  }
  Require(hello->version == cluster::kProtocolVersion,
          "an accepted hello is of the coordinator's version");
  Require(hello->build == RecordedBuild(),
          "an accepted hello is of the coordinator's build");
  Require(hello->role == ConnectionRole::kControl,
          "an accepted hello is for a connection of a role");
  // The greeting, sent again, is the frame it was read from.
  const std::size_t greeting_end = connection.consumed();
  Require(cluster::SendGreeting(connection, MessageKind::kHello, *hello)
              .has_value(),
          "an accepted hello can be sent back");
  Require(std::ranges::equal(connection.sent(), stream.first(greeting_end)),
          "an accepted hello encodes back into its bytes");
  const auto answer = cluster::AwaitAnswer(connection, kNow);
  if (!CheckTokenMessage(connection, stream, greeting_end, answer,
                         cluster::SendAnswer,
                         "a refused answer fails with kUnavailable")) {
    return;
  }
  ReadMessages(connection, stream);
}

// Reads `stream` as a render node that sent `hello`, waiting for the welcome.
void ReadAsRenderNode(std::span<const std::byte> stream,
                      const Greeting& hello) {
  ReplayConnection connection(stream);
  const auto session = cluster::AwaitWelcome(connection, hello, kNow);
  if (!session.has_value()) {
    Require(IsHandshakeFailure(session.error().code()),
            "a refused welcome fails with kUnavailable or "
            "kFailedPrecondition");
    return;
  }
  Require(*session != 0, "a welcome gives a session");
  const std::size_t welcome_end = connection.consumed();
  const auto challenge = cluster::AwaitChallenge(connection, kNow);
  if (!CheckTokenMessage(connection, stream, welcome_end, challenge,
                         cluster::SendChallenge,
                         "a refused challenge fails with kUnavailable")) {
    return;
  }
  const std::size_t challenge_end = connection.consumed();
  const auto verdict = cluster::AwaitVerdict(connection, kNow);
  CheckTokenMessage(connection, stream, challenge_end, verdict,
                    cluster::SendVerdict,
                    "a refused verdict fails with kUnavailable");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point libFuzzer calls with each input, `size` bytes at `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using umbra::cluster::ConnectionRole;
  using umbra::cluster::kProtocolVersion;
  const std::span<const std::byte> stream = umbra::fuzz::InputBytes(data, size);
  umbra::fuzz::ReadAsCoordinator(stream);
  umbra::fuzz::ReadAsRenderNode(stream,
                                {.version = kProtocolVersion,
                                 .role = ConnectionRole::kControl,
                                 .session = 0,
                                 .build = umbra::fuzz::RecordedBuild()});
  return 0;
}
