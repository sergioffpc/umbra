// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The two steps that both drivers of discovery repeat on their sockets: wait
// until something happens, then read what arrived. A driver runs a state
// machine over the network (include/umbra/network/discovery/cluster.h).
//
// 1. WaitUntil sleeps until a message arrives, or until the time when the state
//    machine next has something to do.
// 2. ReceiveAll decodes each message that arrived, and hands it to the state
//    machine.
//
// Announcer (include/umbra/network/discovery/announcer.h) and Finder
// (include/umbra/network/discovery/finder.h) share this code. The sockets are
// those of include/umbra/base/bridge/mdns/socket.h.

#pragma once

#include <chrono>
#include <expected>
#include <functional>
#include <span>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/discovery/cluster.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::discovery::internal {

// The longest that a driver waits at once. So a driver notices a request to
// stop within this time, even when no signal interrupts its wait.
inline constexpr std::chrono::milliseconds kLongestWait{100};

// What a driver does with one message heard, and the address that the
// message came from.
using MessageSink =
    std::function<void(const base::bridge::mdns::Message& message,
                       base::identity::Ipv4Address source)>;

// Waits on `sockets` until the first of four events: a datagram arrives,
// `deadline` passes, kLongestWait passes, or a signal interrupts the wait.
// Fails as base::bridge::mdns::WaitForDatagrams does.
[[nodiscard]] std::expected<void, base::core::Error> WaitUntil(
    std::span<const base::bridge::mdns::Socket> sockets,
    Clock::time_point deadline);

// Hands every message that arrived on `sockets` to `sink`, in the order
// that each socket received them. ReceiveAll drops two kinds of datagram:
//
// - A datagram from a port other than 5353. Everyone who takes full part in
//   mDNS sends from that port, and RFC 6762 (section 6) has a receiver drop a
//   response from any other. ReceiveAll drops the queries too.
// - A datagram that does not decode, with a trace line.
//
// Fails when a socket fails to receive.
[[nodiscard]] std::expected<void, base::core::Error> ReceiveAll(
    std::span<const base::bridge::mdns::Socket> sockets,
    const MessageSink& sink);

}  // namespace umbra::network::discovery::internal

UMBRA_ASSUME_NONNULL_END
