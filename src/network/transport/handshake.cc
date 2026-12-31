// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the messages of the handshake are laid out in bytes, read and checked.
//
// 1. A greeting is a few numbers and strings, one after the other. Each number
//    takes 4 bytes, the lowest first. Each string is its length, as such a
//    number, and then its bytes. This is the hello of the build "1.2" at commit
//    "abc", from the host "render-01"
//    (docs/adr/0077-a-hello-names-the-render-nodes-host.md):
//
//      55 4d 42 52                             the magic, "UMBR"
//      01 00 00 00                             the role, 1
//      00 00 00 00                             the render node's id, 0
//      03 00 00 00  31 2e 32                   the version, "1.2"
//      03 00 00 00  61 62 63                   the commit, "abc"
//      09 00 00 00  72 65 6e 64 65 72 2d 30 31 the host, "render-01"
//
//    A greeting that names no host, such as a welcome, ends at the commit.
// 2. The bytes come from a peer that may be anything. So the reader checks a
//    greeting in this order:
//    a. The magic must be there. A peer that is not umbra is refused here.
//    b. Each length must be within its limit: kMaxBuildFieldBytes for a string
//       of the build, and 1 to kMaxHostBytes for the host. The reader checks
//       the length before it reads the bytes that the length counts.
//    c. Each byte of a string must be a printable character. The build and the
//       host of a peer go to the log, so they must be text.
//    d. No byte may follow the host, or the commit of a greeting without one.
// 3. The end then compares the peer's build with its own. If the two differ, it
//    refuses the peer, and the error names both. Only after that does it look
//    at the role and the id.
// 4. The challenge, the answer and the verdict of the cluster token each have a
//    fixed size. Each is a number, and then a nonce, a proof or both. The
//    reader refuses a payload of another size, or a number that means nothing.
//    src/network/transport/authentication.cc checks the proofs.

#include "handshake.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "bytes.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Build;
using base::core::Error;
using base::core::ErrorCode;
using base::core::FormatBuild;

// The first four bytes of every greeting.
constexpr std::array<std::byte, 4> kMagic = {
    std::byte{'U'},
    std::byte{'M'},
    std::byte{'B'},
    std::byte{'R'},
};

// Where the role starts in a greeting's payload, in bytes, after the magic.
constexpr std::size_t kRoleOffset = 4;
// Where the render node's id starts in a greeting's payload, in bytes.
constexpr std::size_t kRenderNodeOffset = 8;
// Where the build starts in a greeting's payload, after the fixed fields.
constexpr std::size_t kBuildOffset = 12;

static_assert(kRenderNodeOffset + sizeof(base::identity::RenderNodeId) ==
              kBuildOffset);
static_assert(kBuildOffset +
                  (2 * (sizeof(std::uint32_t) + kMaxBuildFieldBytes)) +
                  sizeof(std::uint32_t) + kMaxHostBytes ==
              kMaxGreetingBytes);

// The kUnavailable error of a handshake that failed for `reason`.
Error Failed(std::string_view reason) { return HandshakeFailed(reason); }

// The refusal of a peer whose greeting `peer` is of another build than
// this end's `build`. The error names the peer as `peer_name`, such as "the
// coordinator node". Returns none when the builds match.
std::optional<Error> Mismatch(std::string_view peer_name, const Greeting& peer,
                              const Build& build) {
  if (peer.build != build) {
    return Error(
        ErrorCode::kFailedPrecondition,
        std::format("{} is {} and this one is {}; every machine of "
                    "a cluster runs the same build of umbra",
                    peer_name, FormatBuild(peer.build), FormatBuild(build)));
  }
  return std::nullopt;
}

// Takes a little-endian 32-bit number off the front of `rest`. Returns none
// when `rest` holds fewer than 4 bytes.
std::optional<std::uint32_t> TakeNumber(std::span<const std::byte>& rest) {
  if (rest.size() < sizeof(std::uint32_t)) {
    return std::nullopt;
  }
  const auto number =
      GetBytes<std::uint32_t>(rest.first<sizeof(std::uint32_t)>());
  rest = rest.subspan(sizeof(std::uint32_t));
  return number;
}

// Whether `character` is printable ASCII, from the space to the tilde.
bool IsPrintable(char character) {
  return character >= ' ' && character <= '~';
}

// Whether `field` may be a string of a greeting: printable ASCII of at most
// `limit` bytes.
bool IsGreetingField(std::string_view field, std::uint64_t limit) {
  return field.size() <= limit && std::ranges::all_of(field, IsPrintable);
}

// Takes a string of a greeting off the front of `rest`: its length, then
// its bytes. Returns none when the length exceeds `limit` or the size of
// `rest`. Returns none too when a byte is not printable ASCII.
std::optional<std::string> TakeField(std::span<const std::byte>& rest,
                                     std::uint64_t limit) {
  const auto length = TakeNumber(rest);
  if (!length.has_value() || *length > limit || *length > rest.size()) {
    return std::nullopt;
  }
  const std::span<const std::byte> bytes = rest.first(*length);
  rest = rest.subspan(*length);
  std::string field(bytes.size(), '\0');
  std::ranges::transform(bytes, field.begin(), [](std::byte byte) {
    return static_cast<char>(byte);
  });
  if (!std::ranges::all_of(field, IsPrintable)) {
    return std::nullopt;
  }
  return field;
}

// Takes the host off the front of `rest`, the bytes after the commit. A
// greeting that names no host has none: the host is then empty. Returns none
// when the host's field is not a string of 1 to kMaxHostBytes bytes. A field
// of no bytes is refused, so that a greeting has one encoding.
std::optional<base::identity::HostName> TakeHost(
    std::span<const std::byte>& rest) {
  if (rest.empty()) {
    return base::identity::HostName();
  }
  auto host = TakeField(rest, kMaxHostBytes);
  if (!host.has_value() || host->empty()) {
    return std::nullopt;
  }
  return base::identity::HostName(std::move(*host));
}

// Writes `field`, a string of a greeting, at the front of `out`: its
// length, then its bytes. Returns the part of `out` after it. `out` must
// have room.
std::span<std::byte> PutField(std::string_view field,
                              std::span<std::byte> out) {
  PutBytes(static_cast<std::uint32_t>(field.size()),
           out.first<sizeof(std::uint32_t)>());
  out = out.subspan(sizeof(std::uint32_t));
  std::ranges::transform(field, out.begin(), [](char character) {
    return static_cast<std::byte>(character);
  });
  return out.subspan(field.size());
}

// Why `greeting` cannot be written, or none when it can. A string of its
// build, or its host, is not printable ASCII within its limit.
std::optional<Error> Unwritable(const Greeting& greeting) {
  const Build& build = greeting.build;
  if (!IsGreetingField(build.version, kMaxBuildFieldBytes) ||
      !IsGreetingField(build.commit, kMaxBuildFieldBytes)) {
    return Error(
        ErrorCode::kInvalidArgument,
        std::format("a greeting's build, {}, is not printable ASCII of at "
                    "most {} bytes a string",
                    FormatBuild(build), kMaxBuildFieldBytes));
  }
  if (!IsGreetingField(greeting.host.Text(), kMaxHostBytes)) {
    return Error(
        ErrorCode::kInvalidArgument,
        std::format("a greeting's host, of {} bytes, is not printable ASCII "
                    "of at most {} bytes",
                    greeting.host.Text().size(), kMaxHostBytes));
  }
  return std::nullopt;
}

// Whether `role`, from a peer's greeting, is kControlRole, the only role.
// Any other number off the wire is not a role.
bool IsControlRole(std::uint32_t role) { return role == kControlRole; }

// The greeting whose payload is `payload`. Returns none when the payload is
// not a greeting's, in five cases:
//
// - it is too short;
// - it lacks the magic;
// - TakeField refuses a string of its build;
// - TakeHost refuses its host;
// - bytes follow the host.
std::optional<Greeting> DecodeGreeting(std::span<const std::byte> payload) {
  if (payload.size() < kBuildOffset ||
      !std::ranges::equal(payload.first<kMagic.size()>(), kMagic)) {
    return std::nullopt;
  }
  std::span<const std::byte> rest = payload.subspan(kBuildOffset);
  auto build_version = TakeField(rest, kMaxBuildFieldBytes);
  auto build_commit = TakeField(rest, kMaxBuildFieldBytes);
  if (!build_version.has_value() || !build_commit.has_value()) {
    return std::nullopt;
  }
  auto host = TakeHost(rest);
  if (!host.has_value() || !rest.empty()) {
    return std::nullopt;
  }
  const auto field = [&](std::size_t offset) {
    return GetBytes<std::uint32_t>(
        payload.subspan(offset).first<sizeof(std::uint32_t)>());
  };
  return Greeting{
      .role = field(kRoleOffset),
      .render_node = base::identity::RenderNodeId{field(kRenderNodeOffset)},
      .build =
          {
              .version = std::move(*build_version),
              .commit = std::move(*build_commit),
          },
      .host = std::move(*host),
  };
}

// Waits at most `timeout` for a message of `kind`, checks its kind, and
// decodes its payload with `decode`. The function `decode` returns none for
// a payload that is not of the kind.
template <typename Decode>
auto AwaitMessage(Connection& connection, MessageKind kind,
                  std::chrono::milliseconds timeout, Decode decode)
    -> std::expected<typename std::invoke_result_t<
                         Decode, std::span<const std::byte>>::value_type,
                     Error> {
  const auto received = connection.Receive(timeout);
  if (!received.has_value()) {
    // A frame that is not a message (kOutOfRange) fails the handshake like
    // any other error. Only a peer that is gone keeps its own code.
    const Error& error = received.error();
    return std::unexpected(
        HandshakeFailed(error.message(), error.code() == ErrorCode::kPeerGone
                                             ? ErrorCode::kPeerGone
                                             : ErrorCode::kUnavailable));
  }
  if (received->status == ReceiveStatus::kTimedOut) {
    return std::unexpected(Failed(std::format(
        "no {} within {} ms", MessageKindName(kind), timeout.count())));
  }
  if (received->status == ReceiveStatus::kClosed) {
    return std::unexpected(
        HandshakeFailed(std::format("the connection closed before the {}",
                                    MessageKindName(kind)),
                        ErrorCode::kPeerGone));
  }
  auto decoded =
      received->kind == kind ? decode(received->payload) : std::nullopt;
  if (!decoded.has_value()) {
    return std::unexpected(Failed(
        std::format("the peer sent no umbra {}", MessageKindName(kind))));
  }
  return std::move(*decoded);
}

// Waits at most `timeout` for a greeting of `kind`, checks its kind, and
// decodes it.
std::expected<Greeting, Error> AwaitGreeting(
    Connection& connection, MessageKind kind,
    std::chrono::milliseconds timeout) {
  return AwaitMessage(connection, kind, timeout, DecodeGreeting);
}

// Where the first nonce or proof starts in a message of the token, after
// the 32-bit field.
constexpr std::size_t kAfterField = sizeof(std::uint32_t);

// Whether the end holds a token, read from the field at the front of
// `payload`. The payload holds at least 4 bytes. Returns none when the
// field is neither 0 nor 1.
std::optional<TokenHeld> TakeTokenHeld(std::span<const std::byte> payload) {
  const auto held = static_cast<TokenHeld>(
      GetBytes<std::uint32_t>(payload.first<sizeof(std::uint32_t)>()));
  if (held != TokenHeld::kNo && held != TokenHeld::kYes) {
    return std::nullopt;
  }
  return held;
}

// The `N` bytes of `payload` from `offset`. The payload must hold them.
template <std::size_t N>
std::array<std::byte, N> TakeArray(std::span<const std::byte> payload,
                                   std::size_t offset) {
  std::array<std::byte, N> out{};
  std::ranges::copy(payload.subspan(offset, N), out.begin());
  return out;
}

// The challenge whose payload is `payload`. Returns none when the payload
// has the wrong size or an invalid field.
std::optional<Challenge> DecodeChallenge(std::span<const std::byte> payload) {
  if (payload.size() != kChallengeBytes) {
    return std::nullopt;
  }
  const auto token = TakeTokenHeld(payload);
  if (!token.has_value()) {
    return std::nullopt;
  }
  return Challenge{
      .token = *token,
      .nonce = TakeArray<kNonceBytes>(payload, kAfterField),
  };
}

// The answer whose payload is `payload`. Returns none when the payload has
// the wrong size or an invalid field.
std::optional<Answer> DecodeAnswer(std::span<const std::byte> payload) {
  if (payload.size() != kAnswerBytes) {
    return std::nullopt;
  }
  const auto token = TakeTokenHeld(payload);
  if (!token.has_value()) {
    return std::nullopt;
  }
  return Answer{
      .token = *token,
      .nonce = TakeArray<kNonceBytes>(payload, kAfterField),
      .proof = TakeArray<kProofBytes>(payload, kAfterField + kNonceBytes),
  };
}

// Whether `verdict` is a Verdict, rather than another number off the wire.
bool IsVerdict(Verdict verdict) {
  switch (verdict) {
    case Verdict::kAccepted:
    case Verdict::kWrongProof:
    case Verdict::kTokenMissing:
    case Verdict::kTokenUnexpected:
      return true;
  }
  return false;
}

// The verdict whose payload is `payload`. Returns none when the payload has
// the wrong size or an invalid field.
std::optional<TokenVerdict> DecodeVerdict(std::span<const std::byte> payload) {
  if (payload.size() != kVerdictBytes) {
    return std::nullopt;
  }
  const auto verdict = static_cast<Verdict>(
      GetBytes<std::uint32_t>(payload.first<sizeof(std::uint32_t)>()));
  if (!IsVerdict(verdict)) {
    return std::nullopt;
  }
  return TokenVerdict{
      .verdict = verdict,
      .proof = TakeArray<kProofBytes>(payload, kAfterField),
  };
}

// The payload of a message of the token, of `Size` bytes. It holds
// `field`, then each of `blocks` in turn, which fill the rest.
template <std::size_t Size>
std::array<std::byte, Size> TokenPayload(
    std::uint32_t field,
    std::initializer_list<std::span<const std::byte>> blocks) {
  std::array<std::byte, Size> out{};
  PutBytes(field, std::span(out).template first<sizeof(std::uint32_t)>());
  std::size_t offset = kAfterField;
  for (const std::span<const std::byte> block : blocks) {
    std::ranges::copy(block, std::span(out).subspan(offset).begin());
    offset += block.size();
  }
  return out;
}

}  // namespace

Error HandshakeFailed(std::string_view reason, ErrorCode code) {
  return {code, std::format("the handshake failed: {}", reason)};
}

std::expected<std::vector<std::byte>, Error> EncodeGreeting(
    const Greeting& greeting) {
  if (auto unwritable = Unwritable(greeting)) {
    return std::unexpected(std::move(*unwritable));
  }
  std::array<std::byte, kMaxGreetingBytes> payload{};
  const auto out = std::span(payload);
  std::ranges::copy(kMagic, out.begin());
  PutBytes(greeting.role, out.subspan<kRoleOffset, 4>());
  PutBytes(std::to_underlying(greeting.render_node),
           out.subspan<kRenderNodeOffset, 4>());
  std::span<std::byte> rest =
      PutField(greeting.build.version, out.subspan(kBuildOffset));
  rest = PutField(greeting.build.commit, rest);
  // A greeting that names no host ends here, as in a build without the host.
  if (!greeting.host.IsEmpty()) {
    rest = PutField(greeting.host.Text(), rest);
  }
  const auto encoded = out.first(out.size() - rest.size());
  return std::vector<std::byte>(encoded.begin(), encoded.end());
}

std::expected<void, Error> SendGreeting(Connection& connection,
                                        MessageKind kind,
                                        const Greeting& greeting) {
  const auto payload = EncodeGreeting(greeting);
  if (!payload.has_value()) {
    return std::unexpected(payload.error());
  }
  return connection.Send(kind, *payload);
}

std::expected<void, Error> SendChallenge(Connection& connection,
                                         const Challenge& challenge) {
  const auto payload = TokenPayload<kChallengeBytes>(
      static_cast<std::uint32_t>(challenge.token), {challenge.nonce});
  return connection.Send(MessageKind::kChallenge, payload);
}

std::expected<Challenge, Error> AwaitChallenge(
    Connection& connection, std::chrono::milliseconds timeout) {
  return AwaitMessage(connection, MessageKind::kChallenge, timeout,
                      DecodeChallenge);
}

std::expected<void, Error> SendAnswer(Connection& connection,
                                      const Answer& answer) {
  const auto payload = TokenPayload<kAnswerBytes>(
      static_cast<std::uint32_t>(answer.token), {answer.nonce, answer.proof});
  return connection.Send(MessageKind::kAnswer, payload);
}

std::expected<Answer, Error> AwaitAnswer(Connection& connection,
                                         std::chrono::milliseconds timeout) {
  return AwaitMessage(connection, MessageKind::kAnswer, timeout, DecodeAnswer);
}

std::expected<void, Error> SendVerdict(Connection& connection,
                                       const TokenVerdict& verdict) {
  const auto payload = TokenPayload<kVerdictBytes>(
      static_cast<std::uint32_t>(verdict.verdict), {verdict.proof});
  return connection.Send(MessageKind::kVerdict, payload);
}

std::expected<TokenVerdict, Error> AwaitVerdict(
    Connection& connection, std::chrono::milliseconds timeout) {
  return AwaitMessage(connection, MessageKind::kVerdict, timeout,
                      DecodeVerdict);
}

std::expected<base::identity::RenderNodeId, Error> AwaitWelcome(
    Connection& connection, const Greeting& hello,
    std::chrono::milliseconds timeout) {
  const auto welcome =
      AwaitGreeting(connection, MessageKind::kWelcome, timeout);
  if (!welcome.has_value()) {
    return std::unexpected(welcome.error());
  }
  if (auto mismatch = Mismatch("the coordinator node", *welcome, hello.build)) {
    return std::unexpected(std::move(*mismatch));
  }
  const bool is_answer =
      welcome->role == hello.role &&
      welcome->render_node != base::identity::kNoRenderNode &&
      (hello.render_node == base::identity::kNoRenderNode ||
       welcome->render_node == hello.render_node);
  if (!is_answer) {
    return std::unexpected(Failed(std::format(
        "the coordinator node welcomed a connection of role {} and render "
        "node id {} to a hello for a connection of role {} and render node "
        "id {}",
        welcome->role, welcome->render_node, hello.role, hello.render_node)));
  }
  return welcome->render_node;
}

std::expected<Greeting, Error> AwaitHello(Connection& connection,
                                          const Build& build,
                                          std::chrono::milliseconds timeout) {
  auto hello = AwaitGreeting(connection, MessageKind::kHello, timeout);
  if (!hello.has_value()) {
    return std::unexpected(hello.error());
  }
  if (auto mismatch = Mismatch("the render node", *hello, build)) {
    // The welcome tells the render node this end's build. The render
    // node's own error then names both builds. The refusal stands whether
    // or not the welcome arrives.
    // The welcome names no host. So it ends at the commit, where a build
    // without the host stops reading.
    const Greeting refusal{
        .role = hello->role,
        .render_node = base::identity::kNoRenderNode,
        .build = build,
        .host = {},
    };
    if (const auto told =
            SendGreeting(connection, MessageKind::kWelcome, refusal);
        !told.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "cannot tell a refused render node why: {}",
                      told.error().message());
    }
    connection.Close();
    return std::unexpected(std::move(*mismatch));
  }
  if (!IsControlRole(hello->role)) {
    return std::unexpected(Failed(
        std::format("a hello for a connection of role {}", hello->role)));
  }
  return hello;
}

void WarnRefused(const Endpoint& peer, const Error& reason) {
  UMBRA_LOG_WARNING(kCluster, "refused a connection from {}: {}",
                    FormatEndpoint(peer), reason.message());
}

}  // namespace umbra::network::transport
