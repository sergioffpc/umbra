// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the drivers of both halves of discovery do on the sockets of
// include/umbra/ext/mdns/socket.h, around their state machines. A driver
// waits for the next deadline or the next datagram. Then it hands every mDNS
// message heard to its state machine. Announcer
// (include/umbra/discovery/announcer.h) and Finder
// (include/umbra/discovery/finder.h) share this code.

#pragma once

#include <chrono>
#include <expected>
#include <functional>
#include <span>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"
#include "umbra/ext/mdns/socket.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::discovery::internal {

// The longest that a driver waits at once. So a driver notices a request to
// stop within this time, even when no signal interrupts its wait.
inline constexpr std::chrono::milliseconds kLongestWait{100};

// What a driver does with one message heard, and the address that the
// message came from.
using MessageSink = std::function<void(const ext::mdns::Message& message,
                                       ext::mdns::Ipv4Address source)>;

// Waits on `sockets` until the first of four events: a datagram arrives,
// `deadline` passes, kLongestWait passes, or a signal interrupts the wait.
// Fails as ext::mdns::WaitForDatagrams does.
[[nodiscard]] std::expected<void, core::Error> WaitUntil(
    std::span<const ext::mdns::Socket> sockets, Clock::time_point deadline);

// Hands every message that arrived on `sockets` to `sink`, in the order
// that each socket received them. ReceiveAll drops two kinds of datagram:
//
// - A datagram from a port other than 5353, which is not a responder's.
//   RFC 6762 (section 6) has a receiver drop such a response.
// - A datagram that does not decode, with a trace line.
//
// Fails when a socket fails to receive.
[[nodiscard]] std::expected<void, core::Error> ReceiveAll(
    std::span<const ext::mdns::Socket> sockets, const MessageSink& sink);

}  // namespace umbra::discovery::internal

UMBRA_ASSUME_NONNULL_END
