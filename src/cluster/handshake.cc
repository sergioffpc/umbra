// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the greetings are written, read and checked.
//
// 1. A greeting's payload is the magic "UMBR", then the version, the role
//    and the session, each a little-endian 32-bit number, then the build:
//    its version and its commit, each a little-endian 32-bit length and
//    that many bytes of printable ASCII.
// 2. Reading one, the magic is checked first, so that a peer that is not
//    umbra is refused before its bytes are read as a version. Each length
//    is checked against kMaxBuildFieldBytes before the bytes it counts are
//    read, each byte is printable, so that a peer's build reaches the log
//    as text, and nothing may follow the commit.
// 3. Then the version and the build are compared with this end's, the
//    version first, so that two versions or two builds refuse each other
//    naming both; then the role and the session, which only the same build
//    sends.
// 4. The challenge, the answer and the verdict of the cluster token are of
//    a fixed size each: a little-endian 32-bit field, then a nonce, a
//    proof, or both. A payload of another size, or a field out of its
//    range, is refused; the proofs are checked in
//    src/cluster/authentication.cc.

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
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;

// The first four bytes of every greeting.
constexpr std::array<std::byte, 4> kMagic = {
    std::byte{'U'},
    std::byte{'M'},
    std::byte{'B'},
    std::byte{'R'},
};

// Where each fixed field of a greeting's payload starts, in bytes.
constexpr std::size_t kVersionOffset = 4;
// See kVersionOffset.
constexpr std::size_t kRoleOffset = 8;
// See kVersionOffset.
constexpr std::size_t kSessionOffset = 12;
// Where the build starts, after the fixed fields.
constexpr std::size_t kBuildOffset = 16;

static_assert(kSessionOffset + sizeof(std::uint32_t) == kBuildOffset);
static_assert(kBuildOffset +
                  (2 * (sizeof(std::uint32_t) + kMaxBuildFieldBytes)) ==
              kMaxGreetingBytes);

// The kUnavailable error of a handshake that failed for `reason`.
Error Failed(std::string_view reason) { return HandshakeFailed(reason); }

// The refusal of a peer, `peer_name` ("the coordinator"), whose greeting
// `peer` is of another protocol version or build than this umbra's,
// `version` and `build`; none when it is of both. The version is compared
// first: a peer of another protocol is refused for it, whatever its build.
std::optional<Error> Mismatch(std::string_view peer_name, const Greeting& peer,
                              std::uint32_t version, const Build& build) {
  if (peer.version != version) {
    return Error(ErrorCode::kFailedPrecondition,
                 std::format("{} speaks protocol version {} and this umbra "
                             "version {}; both must be the same",
                             peer_name, peer.version, version));
  }
  if (peer.build != build) {
    return Error(
        ErrorCode::kFailedPrecondition,
        std::format("{} is {} and this one is {}; every machine of "
                    "a cluster runs the same build of umbra",
                    peer_name, FormatBuild(peer.build), FormatBuild(build)));
  }
  return std::nullopt;
}

// Takes a little-endian 32-bit number off the front of `rest`; none when it
// holds fewer bytes.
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

// Whether `field` may be a string of a greeting's build: printable ASCII,
// at most kMaxBuildFieldBytes.
bool IsGreetingField(std::string_view field) {
  return field.size() <= kMaxBuildFieldBytes &&
         std::ranges::all_of(field, IsPrintable);
}

// Takes a string of the build off the front of `rest`, its length then its
// bytes; none when it is longer than kMaxBuildFieldBytes, longer than
// `rest`, or holds a byte that is not printable ASCII.
std::optional<std::string> TakeBuildField(std::span<const std::byte>& rest) {
  const auto length = TakeNumber(rest);
  if (!length.has_value() || *length > kMaxBuildFieldBytes ||
      *length > rest.size()) {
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

// Writes `field`, a string of the build, at the front of `out`, its length
// then its bytes, and returns what of `out` follows it. `out` has room.
std::span<std::byte> PutBuildField(std::string_view field,
                                   std::span<std::byte> out) {
  PutBytes(static_cast<std::uint32_t>(field.size()),
           out.first<sizeof(std::uint32_t)>());
  out = out.subspan(sizeof(std::uint32_t));
  std::ranges::transform(field, out.begin(), [](char character) {
    return static_cast<std::byte>(character);
  });
  return out.subspan(field.size());
}

// Whether `role` is a role, rather than another number off the wire.
bool IsRole(ConnectionRole role) { return role == ConnectionRole::kControl; }

// The greeting whose payload is `payload`; none when it is not a
// greeting's: too short, without the magic, with a string of the build
// that TakeBuildField refuses, or with bytes after the commit.
std::optional<Greeting> DecodeGreeting(std::span<const std::byte> payload) {
  if (payload.size() < kBuildOffset ||
      !std::ranges::equal(payload.first<kMagic.size()>(), kMagic)) {
    return std::nullopt;
  }
  std::span<const std::byte> rest = payload.subspan(kBuildOffset);
  auto build_version = TakeBuildField(rest);
  auto build_commit = TakeBuildField(rest);
  if (!build_version.has_value() || !build_commit.has_value() ||
      !rest.empty()) {
    return std::nullopt;
  }
  const auto field = [&](std::size_t offset) {
    return GetBytes<std::uint32_t>(
        payload.subspan(offset).first<sizeof(std::uint32_t)>());
  };
  return Greeting{
      .version = field(kVersionOffset),
      .role = static_cast<ConnectionRole>(field(kRoleOffset)),
      .session = field(kSessionOffset),
      .build =
          {
              .version = std::move(*build_version),
              .commit = std::move(*build_commit),
          },
  };
}

// Waits at most `timeout` for a message of `kind` and decodes its payload
// with `decode`, which gives none for a payload that is not of the kind;
// having checked its kind.
template <typename Decode>
auto AwaitMessage(Connection& connection, MessageKind kind,
                  std::chrono::milliseconds timeout, Decode decode)
    -> std::expected<typename std::invoke_result_t<
                         Decode, std::span<const std::byte>>::value_type,
                     Error> {
  const auto received = connection.Receive(timeout);
  if (!received.has_value()) {
    return std::unexpected(Failed(received.error().message()));
  }
  if (received->status == ReceiveStatus::kTimedOut) {
    return std::unexpected(Failed(std::format(
        "no {} within {} ms", MessageKindName(kind), timeout.count())));
  }
  if (received->status == ReceiveStatus::kClosed) {
    return std::unexpected(Failed(std::format(
        "the connection closed before the {}", MessageKindName(kind))));
  }
  auto decoded =
      received->kind == kind ? decode(received->payload) : std::nullopt;
  if (!decoded.has_value()) {
    return std::unexpected(Failed(
        std::format("the peer sent no umbra {}", MessageKindName(kind))));
  }
  return std::move(*decoded);
}

// Waits at most `timeout` for a greeting of `kind` and decodes it, having
// checked its kind.
std::expected<Greeting, Error> AwaitGreeting(
    Connection& connection, MessageKind kind,
    std::chrono::milliseconds timeout) {
  return AwaitMessage(connection, kind, timeout, DecodeGreeting);
}

// Where the nonce or the proof of a message of the token starts, after its
// 32-bit field.
constexpr std::size_t kAfterField = sizeof(std::uint32_t);

// The field at the front of `payload`, which holds at least 4 bytes:
// whether the end holds a token; none when it is neither 0 nor 1.
std::optional<TokenHeld> TakeTokenHeld(std::span<const std::byte> payload) {
  const auto held = static_cast<TokenHeld>(
      GetBytes<std::uint32_t>(payload.first<sizeof(std::uint32_t)>()));
  if (held != TokenHeld::kNo && held != TokenHeld::kYes) {
    return std::nullopt;
  }
  return held;
}

// The `N` bytes of `payload` from `offset`, which it holds.
template <std::size_t N>
std::array<std::byte, N> TakeArray(std::span<const std::byte> payload,
                                   std::size_t offset) {
  std::array<std::byte, N> out{};
  std::ranges::copy(payload.subspan(offset, N), out.begin());
  return out;
}

// The challenge whose payload is `payload`; none when it is not one.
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

// The answer whose payload is `payload`; none when it is not one.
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

// The verdict whose payload is `payload`; none when it is not one.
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

// The payload of a message of the token, of `Size` bytes: `field`, then
// each of `blocks` in turn, which fill the rest.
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

Error HandshakeFailed(std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("the handshake failed: {}", reason)};
}

std::expected<std::vector<std::byte>, Error> EncodeGreeting(
    const Greeting& greeting) {
  const Build& build = greeting.build;
  if (!IsGreetingField(build.version) || !IsGreetingField(build.commit)) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("a greeting's build, {}, is not printable ASCII of at "
                    "most {} bytes a string",
                    FormatBuild(build), kMaxBuildFieldBytes)));
  }
  std::array<std::byte, kMaxGreetingBytes> payload{};
  const auto out = std::span(payload);
  std::ranges::copy(kMagic, out.begin());
  PutBytes(greeting.version, out.subspan<kVersionOffset, 4>());
  PutBytes(greeting.role, out.subspan<kRoleOffset, 4>());
  PutBytes(greeting.session, out.subspan<kSessionOffset, 4>());
  const std::span<std::byte> after_version =
      PutBuildField(build.version, out.subspan(kBuildOffset));
  const std::span<std::byte> after_commit =
      PutBuildField(build.commit, after_version);
  const auto encoded = out.first(out.size() - after_commit.size());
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

std::expected<std::uint32_t, Error> AwaitWelcome(
    Connection& connection, const Greeting& hello,
    std::chrono::milliseconds timeout) {
  const auto welcome =
      AwaitGreeting(connection, MessageKind::kWelcome, timeout);
  if (!welcome.has_value()) {
    return std::unexpected(welcome.error());
  }
  if (auto mismatch =
          Mismatch("the coordinator", *welcome, hello.version, hello.build)) {
    return std::unexpected(std::move(*mismatch));
  }
  const bool is_answer =
      welcome->role == hello.role && welcome->session != 0 &&
      (hello.session == 0 || welcome->session == hello.session);
  if (!is_answer) {
    return std::unexpected(Failed(std::format(
        "the coordinator welcomed a {} connection of session {} to a hello "
        "for a {} connection of session {}",
        ConnectionRoleName(welcome->role), welcome->session,
        ConnectionRoleName(hello.role), hello.session)));
  }
  return welcome->session;
}

std::expected<Greeting, Error> AwaitHello(Connection& connection,
                                          std::uint32_t version,
                                          const Build& build,
                                          std::chrono::milliseconds timeout) {
  auto hello = AwaitGreeting(connection, MessageKind::kHello, timeout);
  if (!hello.has_value()) {
    return std::unexpected(hello.error());
  }
  if (auto mismatch = Mismatch("the render node", *hello, version, build)) {
    // The welcome tells the render node this end's version and build, so that
    // its own error names both; the refusal stands whether or not it
    // arrives.
    const Greeting refusal{
        .version = version,
        .role = hello->role,
        .session = 0,
        .build = build,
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
  if (!IsRole(hello->role)) {
    return std::unexpected(
        Failed(std::format("a hello for a connection of role {}",
                           static_cast<std::uint32_t>(hello->role))));
  }
  return hello;
}

void WarnRefused(const Endpoint& peer, const Error& reason) {
  UMBRA_LOG_WARNING(kCluster, "refused a connection from {}: {}",
                    FormatEndpoint(peer), reason.message());
}

}  // namespace umbra::cluster
