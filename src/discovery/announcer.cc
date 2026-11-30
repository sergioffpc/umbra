// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator's announcement of its cluster over the network, declared
// in include/umbra/discovery/announcer.h.
//
// How Start claims the name:
//   1. Read the machine's host name, up to its first dot, for the SRV
//      record's host.
//   2. Encode each socket's probe, announcement and goodbye once, the
//      instance with the socket's own address.
//   3. Exchange messages on the caller's thread until the responder leaves
//      probing: a conflict fails the start, naming the machine; otherwise
//      the first announcement has gone out.
//   4. Start the thread, which goes on exchanging until it is stopped:
//      the second announcement, then the answers.
// The destructor stops the thread first, and only then sends the goodbyes
// on the sockets the thread used.

#include "umbra/discovery/announcer.h"

#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <random>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "exchange.h"
#include "names.h"
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/log.h"
#include "umbra/core/version.h"
#include "umbra/discovery/cluster.h"
#include "umbra/discovery/responder.h"
#include "umbra/ext/mdns/records.h"
#include "umbra/ext/mdns/socket.h"

namespace umbra::discovery {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::discovery::internal::kMaxLabel;
using ::umbra::ext::mdns::Instance;
using ::umbra::ext::mdns::Socket;

// Room for the longest host name POSIX allows, 255 bytes, and its NUL;
// Linux allows 64.
constexpr std::size_t kHostNameBytes = 256;

// The machine's host name up to its first dot, "render-01" of
// "render-01.example.com". Fails with kUnavailable when the system cannot
// say it, and kInvalidArgument when it is no label of 1 to 63 bytes.
std::expected<std::string, Error> HostLabel() {
  // One byte more than gethostname may fill, so that the name always ends
  // in a NUL, even when the system cut it.
  std::array<char, kHostNameBytes + 1> name{};
  if (gethostname(name.data(), name.size() - 1) != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot read the host name: {}",
                          std::system_category().message(errno))));
  }
  std::string label = internal::FirstLabel(std::string_view(name.data()));
  if (label.empty() || label.size() > kMaxLabel) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("the host name '{}' does not start with a DNS label of "
                    "1 to {} bytes",
                    std::string_view(name.data()), kMaxLabel)));
  }
  return label;
}

// The instance a coordinator on `host` claims for `service`, with no
// address: each socket gives its own.
Instance InstanceOf(const Service& service, std::string_view host) {
  return {
      .name = std::string(service.cluster),
      .host = std::string(host),
      .port = service.port,
      .addresses = {},
      .txt =
          {
              {
                  .key = std::string(kProtocolKey),
                  .value = std::to_string(service.protocol),
              },
              {
                  .key = std::string(kVersionKey),
                  .value = std::string(core::Version()),
              },
          },
  };
}

// The messages of `instance` as `socket` sends them: with the socket's
// interface address as the A record.
std::expected<Announcer::Encoded, Error> EncodeFor(const Socket& socket,
                                                   Instance instance) {
  instance.addresses = {socket.address()};
  auto probe = ext::mdns::EncodeProbe(instance);
  auto announcement = ext::mdns::EncodeAnnouncement(instance);
  auto goodbye = ext::mdns::EncodeGoodbye(instance);
  for (const auto* encoded : {&probe, &announcement, &goodbye}) {
    if (!encoded->has_value()) {
      return std::unexpected(encoded->error());
    }
  }
  return Announcer::Encoded{
      .probe = std::move(*probe),
      .announcement = std::move(*announcement),
      .goodbye = std::move(*goodbye),
  };
}

}  // namespace

std::expected<std::unique_ptr<Announcer>, Error> Announcer::Start(
    std::vector<Socket> sockets, const Service& service) {
  auto host = HostLabel();
  if (!host.has_value()) {
    return std::unexpected(host.error());
  }
  const Instance instance = InstanceOf(service, *host);
  std::vector<Encoded> messages;
  for (const Socket& socket : sockets) {
    auto encoded = EncodeFor(socket, instance);
    if (!encoded.has_value()) {
      return std::unexpected(encoded.error());
    }
    messages.push_back(std::move(*encoded));
  }
  auto announcer = std::make_unique<Announcer>(
      Key{}, std::move(sockets),
      Responder(instance, std::random_device{}(), Clock::now()),
      std::move(messages), std::move(*host));
  if (auto probed = announcer->Probe(service.cluster); !probed.has_value()) {
    return std::unexpected(probed.error());
  }
  announcer->thread_ = std::jthread(
      [self = announcer.get(), cluster = std::string(service.cluster)](
          const std::stop_token& stop) { self->Run(stop, cluster); });
  return announcer;
}

Announcer::Announcer(Key /*key*/, std::vector<Socket> sockets,
                     Responder responder, std::vector<Encoded> messages,
                     std::string host)
    : sockets_(std::move(sockets)),
      responder_(std::move(responder)),
      messages_(std::move(messages)),
      host_(std::move(host)) {}

Announcer::~Announcer() {
  // An announcer that failed to probe never announced, and has nothing to
  // withdraw.
  if (!thread_.joinable()) {
    return;
  }
  thread_.request_stop();
  thread_.join();
  for (const auto& [socket, encoded] : std::views::zip(sockets_, messages_)) {
    if (auto sent = socket.Send(encoded.goodbye); !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "mdns: no goodbye on {}: {}",
                      socket.interface_name(), sent.error().message());
    }
  }
}

std::expected<void, Error> Announcer::SendDue() {
  for (auto outgoing = responder_.Poll(Clock::now()); outgoing.has_value();
       outgoing = responder_.Poll(Clock::now())) {
    if (auto sent = SendOnEverySocket(*outgoing); !sent.has_value()) {
      return sent;
    }
  }
  return {};
}

std::expected<void, Error> Announcer::SendOnEverySocket(Outgoing kind) {
  for (const auto& [socket, encoded] : std::views::zip(sockets_, messages_)) {
    const std::span<const std::byte> bytes =
        kind == Outgoing::kProbe ? encoded.probe : encoded.announcement;
    if (auto sent = socket.Send(bytes); !sent.has_value()) {
      return sent;
    }
  }
  return {};
}

std::expected<std::vector<Rival>, Error> Announcer::Exchange() {
  if (auto sent = SendDue(); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (auto waited = internal::WaitUntil(sockets_, responder_.Deadline());
      !waited.has_value()) {
    return std::unexpected(waited.error());
  }
  std::vector<Rival> rivals;
  auto received = internal::ReceiveAll(
      sockets_,
      [&](const ext::mdns::Message& message, ext::mdns::Ipv4Address source) {
        if (auto rival = responder_.Receive(message, source, Clock::now())) {
          rivals.push_back(std::move(*rival));
        }
      });
  if (!received.has_value()) {
    return std::unexpected(received.error());
  }
  return rivals;
}

std::expected<void, Error> Announcer::Probe(std::string_view cluster) {
  while (responder_.state() == ResponderState::kProbing) {
    if (auto exchanged = Exchange(); !exchanged.has_value()) {
      return std::unexpected(exchanged.error());
    }
  }
  if (const auto& conflict = responder_.conflict(); conflict.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("the cluster '{}' has a coordinator already, on {}; stop "
                    "it, or give this cluster another name",
                    cluster, Describe(*conflict))));
  }
  return {};
}

void Announcer::Run(const std::stop_token& stop, const std::string& cluster) {
  core::ConfigureThreadFloatingPoint();
  while (!stop.stop_requested()) {
    auto rivals = Exchange();
    if (!rivals.has_value()) {
      // A failure of the network may pass: the next exchange tries again,
      // after a pause, so that a failure that lasts does not spin.
      UMBRA_LOG_DEBUG(kCluster, "mdns: {}", rivals.error().message());
      std::this_thread::sleep_for(internal::kLongestWait);
      continue;
    }
    for (const Rival& rival : *rivals) {
      UMBRA_LOG_WARNING(kCluster,
                        "the cluster '{}' is announced by {} too; announcing "
                        "it again",
                        cluster, Describe(rival));
    }
  }
}

}  // namespace umbra::discovery
