// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the Announcer claims a cluster's name, keeps it announced, and withdraws
// it. include/umbra/network/discovery/announcer.h says what it is for.
//
// How Start claims the name:
//
// 1. It reads the machine's host name, up to its first dot, for the SRV
//    record.
// 2. It encodes the three messages of each socket once: the probe, the
//    announcement and the goodbye. The sockets' announcements differ in the
//    address that they give.
// 3. It exchanges messages on the caller's thread until the responder stops
//    probing. If another machine has the name, Start fails and says which.
//    Otherwise the first announcement is out.
// 4. It starts the Announcer's thread. The thread goes on exchanging messages
//    until it is stopped: first it sends the second announcement, then the
//    answers.
//
// One exchange, in either thread, sends what is due, waits for a message or for
// the next time that something is due, and hands the responder what arrived.
//
// The destructor stops the thread first, and then sends the goodbyes. So only
// one thread uses the sockets at a time, and no answer follows a goodbye.

#include "umbra/network/discovery/announcer.h"

#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <random>
#include <ranges>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "exchange.h"
#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/network/discovery/cluster.h"
#include "umbra/network/discovery/responder.h"

namespace umbra::network::discovery {
namespace {

using ::umbra::base::bridge::mdns::Instance;
using ::umbra::base::bridge::mdns::Socket;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The instance that a coordinator node on `host` claims for `service`. It holds
// no address, since each socket gives its own.
Instance InstanceOf(const Service& service,
                    const base::identity::HostName& host) {
  return {
      .service_type = std::string(kServiceType),
      .name = std::string(service.cluster.Text()),
      .host = host,
      .port = service.port,
      .addresses = {},
      .txt = TxtOf(base::core::ThisBuild()),
  };
}

// Encodes the messages of `instance` as `socket` sends them. The announcement
// gives the address of the socket's interface.
std::expected<Announcer::Encoded, Error> EncodeFor(const Socket& socket,
                                                   Instance instance) {
  instance.addresses = {socket.address()};
  auto probe = base::bridge::mdns::EncodeProbe(instance);
  auto announcement = base::bridge::mdns::EncodeAnnouncement(instance);
  auto goodbye = base::bridge::mdns::EncodeGoodbye(instance);
  for (const auto* const encoded : {&probe, &announcement, &goodbye}) {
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
      [self = announcer.get(), cluster = service.cluster](
          const std::stop_token& stop) { self->Run(stop, cluster); });
  return announcer;
}

Announcer::Announcer(Key /*key*/, std::vector<Socket> sockets,
                     Responder responder, std::vector<Encoded> messages,
                     base::identity::HostName host)
    : sockets_(std::move(sockets)),
      responder_(std::move(responder)),
      messages_(std::move(messages)),
      host_(std::move(host)) {}

Announcer::~Announcer() {
  // An announcer whose probing failed never announced. It has nothing to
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
      sockets_, [&](const base::bridge::mdns::Message& message,
                    base::identity::Ipv4Address source) {
        if (auto rival = responder_.Receive(message, source, Clock::now())) {
          rivals.push_back(std::move(*rival));
        }
      });
  if (!received.has_value()) {
    return std::unexpected(received.error());
  }
  return rivals;
}

std::expected<void, Error> Announcer::Probe(const ClusterName& cluster) {
  while (responder_.state() == ResponderState::kProbing) {
    if (auto exchanged = Exchange(); !exchanged.has_value()) {
      return std::unexpected(exchanged.error());
    }
  }
  if (const auto& conflict = responder_.conflict(); conflict.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format(
            "the cluster '{}' has a coordinator node already, on {}; stop "
            "it, or give this cluster another name",
            cluster, Describe(*conflict))));
  }
  return {};
}

void Announcer::Run(const std::stop_token& stop, const ClusterName& cluster) {
  base::thread::ConfigureThread("announcer");
  while (!stop.stop_requested()) {
    auto rivals = Exchange();
    if (!rivals.has_value()) {
      // A failure of the network may pass. The next exchange tries again
      // after a pause, so a lasting failure does not spin.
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

}  // namespace umbra::network::discovery
