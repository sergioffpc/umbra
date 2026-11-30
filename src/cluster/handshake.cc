// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the greetings are written, read and checked.
//
// 1. A greeting's payload is the magic "UMBR", then the version, the role
//    and the session, each a little-endian 32-bit number.
// 2. Reading one, the magic is checked first, so that a peer that is not
//    umbra is refused before its bytes are read as a version; then the
//    version, so that two versions refuse each other naming both; then the
//    role and the session, which only an umbra of the same version sends.

#include "handshake.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <span>
#include <string_view>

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

// Where each field of a greeting's payload starts, in bytes.
constexpr std::size_t kVersionOffset = 4;
// See kVersionOffset.
constexpr std::size_t kRoleOffset = 8;
// See kVersionOffset.
constexpr std::size_t kSessionOffset = 12;

static_assert(kSessionOffset + sizeof(std::uint32_t) == kGreetingBytes);

// The kUnavailable error of a handshake that failed for `reason`.
Error Failed(std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("the handshake failed: {}", reason)};
}

// The error of a peer, `peer_name` ("the coordinator"), that speaks
// protocol version `peer` to an umbra of version `own`.
Error VersionMismatch(std::string_view peer_name, std::uint32_t peer,
                      std::uint32_t own) {
  return {ErrorCode::kUnavailable,
          std::format("{} speaks protocol version {} and this umbra version "
                      "{}; both must be the same",
                      peer_name, peer, own)};
}

// Whether `role` is a role, rather than another number off the wire.
bool IsRole(ConnectionRole role) {
  return role == ConnectionRole::kControl || role == ConnectionRole::kData;
}

// Waits at most `timeout` for a greeting of `kind` and decodes it, having
// checked its kind, its size and its magic.
std::expected<Greeting, Error> AwaitGreeting(
    Connection& connection, MessageKind kind,
    std::chrono::milliseconds timeout) {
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
  const std::span<const std::byte> payload = received->payload;
  if (received->kind != kind || payload.size() != kGreetingBytes ||
      !std::ranges::equal(payload.first<kMagic.size()>(), kMagic)) {
    return std::unexpected(Failed(
        std::format("the peer sent no umbra {}", MessageKindName(kind))));
  }
  const auto field = [&](std::size_t offset) {
    return GetBytes<std::uint32_t>(
        payload.subspan(offset).first<sizeof(std::uint32_t)>());
  };
  return Greeting{
      .version = field(kVersionOffset),
      .role = static_cast<ConnectionRole>(field(kRoleOffset)),
      .session = field(kSessionOffset),
  };
}

}  // namespace

std::expected<void, Error> SendGreeting(Connection& connection,
                                        MessageKind kind,
                                        const Greeting& greeting) {
  std::array<std::byte, kGreetingBytes> payload{};
  const auto out = std::span(payload);
  std::ranges::copy(kMagic, out.begin());
  PutBytes(greeting.version, out.subspan<kVersionOffset, 4>());
  PutBytes(greeting.role, out.subspan<kRoleOffset, 4>());
  PutBytes(greeting.session, out.subspan<kSessionOffset, 4>());
  return connection.Send(kind, payload);
}

std::expected<std::uint32_t, Error> AwaitWelcome(
    Connection& connection, const Greeting& hello,
    std::chrono::milliseconds timeout) {
  const auto welcome =
      AwaitGreeting(connection, MessageKind::kWelcome, timeout);
  if (!welcome.has_value()) {
    return std::unexpected(welcome.error());
  }
  if (welcome->version != hello.version) {
    return std::unexpected(
        VersionMismatch("the coordinator", welcome->version, hello.version));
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
                                          std::chrono::milliseconds timeout) {
  const auto hello = AwaitGreeting(connection, MessageKind::kHello, timeout);
  if (!hello.has_value()) {
    return std::unexpected(hello.error());
  }
  if (hello->version != version) {
    // The welcome tells the worker this end's version, so that its own
    // error names both; the refusal stands whether or not it arrives.
    const Greeting refusal{.version = version, .role = hello->role};
    if (const auto told =
            SendGreeting(connection, MessageKind::kWelcome, refusal);
        !told.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "cannot tell a refused worker why: {}",
                      told.error().message());
    }
    connection.Close();
    return std::unexpected(
        VersionMismatch("the worker", hello->version, version));
  }
  if (!IsRole(hello->role)) {
    return std::unexpected(
        Failed(std::format("a hello for a connection of role {}",
                           static_cast<std::uint32_t>(hello->role))));
  }
  return *hello;
}

void WarnRefused(const Endpoint& peer, const Error& reason) {
  UMBRA_LOG_WARNING(kCluster, "refused a connection from {}: {}",
                    FormatEndpoint(peer), reason.message());
}

}  // namespace umbra::cluster
