// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the drivers of both halves of discovery do on the sockets of
// include/umbra/ext/mdns/socket.h, around their state machines: wait for
// the next deadline or the next datagram, and hand every mDNS message
// heard to the state machine. Announcer (include/umbra/discovery/
// announcer.h) and Finder (include/umbra/discovery/finder.h) share it.

#ifndef UMBRA_DISCOVERY_EXCHANGE_H_
#define UMBRA_DISCOVERY_EXCHANGE_H_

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

// The longest a driver waits at once, so that it notices a request to stop
// within this time even when no signal interrupts its wait.
inline constexpr std::chrono::milliseconds kLongestWait{100};

// What a driver does with one message heard, and the address it came from.
using MessageSink = std::function<void(const ext::mdns::Message& message,
                                       ext::mdns::Ipv4Address source)>;

// Waits on `sockets` until a datagram arrives, `deadline` passes, kLongestWait
// passes, or a signal interrupts the wait. Fails as
// ext::mdns::WaitForDatagrams does.
[[nodiscard]] std::expected<void, core::Error> WaitUntil(
    std::span<const ext::mdns::Socket> sockets, Clock::time_point deadline);

// Hands every message that has arrived on `sockets` to `sink`, in the order
// each socket received them. A datagram from a port other than 5353 is not
// a responder's and is dropped, as RFC 6762 (section 6) asks of a response,
// and so is one that does not decode, with a trace line. Fails when a
// socket fails to receive.
[[nodiscard]] std::expected<void, core::Error> ReceiveAll(
    std::span<const ext::mdns::Socket> sockets, const MessageSink& sink);

}  // namespace umbra::discovery::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DISCOVERY_EXCHANGE_H_
