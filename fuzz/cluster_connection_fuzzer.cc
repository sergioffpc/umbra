// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the framing and the handshake of the connections
// between a coordinator node and its render nodes
// (include/umbra/network/transport/frame.h,
// include/umbra/network/transport/transport.h). The input is a stream of bytes
// from a peer that nobody vouches for. A coordinator node accepts any machine
// that connects. A render node reads whatever answers at its coordinator node's
// address. See fuzz/fuzz.h for fuzzing.
//
// The two readers. The target reads the stream as each end reads it,
// through a connection in memory (fuzz/replay_connection.h):
//
// - A coordinator node waits for a hello, and for the answer to its challenge
//   of the cluster token. Then it reads every message after them.
// - A render node waits for the welcome to its hello, the challenge and the
//   verdict (include/umbra/network/transport/token.h).
//
// The contract, on any stream:
//
// - The handshake gives a greeting that passes its checks, or it fails. It
//   fails with kUnavailable, with kPeerGone when the stream ends first, or
//   with kFailedPrecondition for another build.
// - A greeting that passes is checked further. The coordinator node's hello is
//   of its build and a role, and encodes back into the bytes it came from,
//   with its host or without one. The render node's id is not that of no
//   render node.
// - The token's challenge, answer and verdict each decode, or fail with
//   kUnavailable or kPeerGone. Each one that decodes encodes back into the
//   bytes it came from. The target does not check the proofs, since the
//   parsers are what it tests.
// - Every message that Receive gives has a kind, and a payload within the
//   kind's MaxPayload. Its header, encoded again, is the 12 bytes that
//   framed it in the stream.
// - A Receive that fails gives kPeerGone or kOutOfRange. kPeerGone is for a
//   stream that ends within a message.
//
// 1. Read the stream as a coordinator node: the hello, the answer, then the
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
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/message.h"

namespace umbra::fuzz {
namespace {

using base::core::ErrorCode;
using network::transport::Greeting;
using network::transport::kControlRole;
using network::transport::MessageKind;
using network::transport::ReceiveStatus;

// The timeout of every wait. A connection in memory never waits.
constexpr std::chrono::milliseconds kNow{0};

// Whether `code` is that of a message of the handshake that did not come.
// kPeerGone is for a stream that ended first. kUnavailable is for bytes that
// are not the message.
bool IsMissingMessage(ErrorCode code) {
  return code == ErrorCode::kUnavailable || code == ErrorCode::kPeerGone;
}

// Whether `code` is that of a failed greeting. kFailedPrecondition is for a
// peer of another version or build. Any other failure is a missing message's.
bool IsHandshakeFailure(ErrorCode code) {
  return IsMissingMessage(code) || code == ErrorCode::kFailedPrecondition;
}

// Checks `decoded`, which `connection` read from `stream`. Either `decoded`
// failed as a missing message, or `send` encodes it back into the bytes it
// was read from. `what` names it in a failure. Gives whether it decoded.
template <typename T, typename Send>
bool CheckTokenMessage(ReplayConnection& connection,
                       std::span<const std::byte> stream, std::size_t start,
                       const std::expected<T, base::core::Error>& decoded,
                       Send send, const char* what) {
  if (!decoded.has_value()) {
    Require(IsMissingMessage(decoded.error().code()), what);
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

// Checks the messages of `connection` after the handshake. It reads until
// `stream` ends or a frame is refused.
void ReadMessages(ReplayConnection& connection,
                  std::span<const std::byte> stream) {
  while (true) {
    const auto received = connection.Receive(kNow);
    if (!received.has_value()) {
      const ErrorCode code = received.error().code();
      Require(code == ErrorCode::kPeerGone || code == ErrorCode::kOutOfRange,
              "a Receive fails with kPeerGone or kOutOfRange");
      return;
    }
    if (received->status != ReceiveStatus::kMessage) {
      Require(received->status == ReceiveStatus::kClosed,
              "a stream that ends between messages closes the connection");
      return;
    }
    const std::size_t length = received->payload.size();
    const auto limit = network::transport::MaxPayload(received->kind);
    Require(limit.has_value() && length <= *limit,
            "a message's payload is within its kind's MaxPayload");
    // The message ends where the stream was read up to. Its header lies just
    // before its payload.
    const std::size_t end = connection.consumed();
    Require(end >= length + network::transport::kFrameHeaderBytes,
            "a message lies within the stream read so far");
    const auto header =
        stream.subspan(end - length - network::transport::kFrameHeaderBytes,
                       network::transport::kFrameHeaderBytes);
    Require(std::ranges::equal(
                network::transport::EncodeFrameHeader(received->kind, length),
                header),
            "a frame's header encodes back into its bytes");
  }
}

// Reads `stream` as a coordinator node: its hello, then the messages after it.
void ReadAsCoordinatorNode(std::span<const std::byte> stream) {
  ReplayConnection connection(stream);
  const auto hello =
      network::transport::AwaitHello(connection, RecordedBuild(), kNow);
  if (!hello.has_value()) {
    Require(IsHandshakeFailure(hello.error().code()),
            "a refused hello fails with kUnavailable, kPeerGone or "
            "kFailedPrecondition");
    return;
  }
  Require(hello->build == RecordedBuild(),
          "an accepted hello is of the coordinator node's build");
  Require(hello->role == kControlRole,
          "an accepted hello is for a connection of a role");
  // The greeting, sent again, is the frame it was read from.
  const std::size_t greeting_end = connection.consumed();
  Require(
      network::transport::SendGreeting(connection, MessageKind::kHello, *hello)
          .has_value(),
      "an accepted hello can be sent back");
  Require(std::ranges::equal(connection.sent(), stream.first(greeting_end)),
          "an accepted hello encodes back into its bytes");
  const auto answer = network::transport::AwaitAnswer(connection, kNow);
  if (!CheckTokenMessage(
          connection, stream, greeting_end, answer,
          network::transport::SendAnswer,
          "a refused answer fails with kUnavailable or kPeerGone")) {
    return;
  }
  ReadMessages(connection, stream);
}

// Reads `stream` as a render node that sent `hello`, waiting for the welcome.
void ReadAsRenderNode(std::span<const std::byte> stream,
                      const Greeting& hello) {
  ReplayConnection connection(stream);
  const auto render_node =
      network::transport::AwaitWelcome(connection, hello, kNow);
  if (!render_node.has_value()) {
    Require(IsHandshakeFailure(render_node.error().code()),
            "a refused welcome fails with kUnavailable, kPeerGone or "
            "kFailedPrecondition");
    return;
  }
  Require(*render_node != base::identity::kNoRenderNode,
          "a welcome gives a render node its id");
  const std::size_t welcome_end = connection.consumed();
  const auto challenge = network::transport::AwaitChallenge(connection, kNow);
  if (!CheckTokenMessage(
          connection, stream, welcome_end, challenge,
          network::transport::SendChallenge,
          "a refused challenge fails with kUnavailable or kPeerGone")) {
    return;
  }
  const std::size_t challenge_end = connection.consumed();
  const auto verdict = network::transport::AwaitVerdict(connection, kNow);
  CheckTokenMessage(connection, stream, challenge_end, verdict,
                    network::transport::SendVerdict,
                    "a refused verdict fails with kUnavailable or kPeerGone");
}

}  // namespace
}  // namespace umbra::fuzz

// The entry point that libFuzzer calls with each input, `size` bytes at
// `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  using umbra::network::transport::kControlRole;
  const std::span<const std::byte> stream = umbra::fuzz::InputBytes(data, size);
  umbra::fuzz::ReadAsCoordinatorNode(stream);
  umbra::fuzz::ReadAsRenderNode(
      stream, {.role = kControlRole,
               .render_node = umbra::base::identity::kNoRenderNode,
               .build = umbra::fuzz::RecordedBuild(),
               .host = {}});
  return 0;
}
