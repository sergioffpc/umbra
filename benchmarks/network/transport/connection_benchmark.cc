// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a cluster connection
// (include/umbra/network/transport/connection.h). They measure how fast its
// messages cross, and how long one message takes there and back. The payloads
// run from 64 B, a block request's size, to 1 MiB, the largest that a message
// carries. The connection runs in memory, and over TCP on the loopback.
//
// A distributed render moves two kinds of traffic:
// - Partial films cross chunk after chunk. They are large and one-way.
//   Throughput bounds them: the bytes per second that a stream of messages
//   sustains. BM_Throughput measures it as bytes_per_second.
// - Small messages, such as a block request and its block, wait for their
//   answer. The round trip bounds them: the time from a send to the peer's
//   reply. BM_RoundTrip measures it as p50_us and p99_us, in microseconds. Half
//   of the round trips take no longer than p50_us, the median. Of every 100,
//   99 take no longer than p99_us, the 99th percentile.
//
// A large round trip times both: two transfers back to back.
//
// The connection in memory (tests/network/transport/in_memory_transport.h)
// costs the framing, the copies into and out of its queue, and the locks. It
// involves no kernel. It measures what every message costs, whatever the link.
// Over TCP, each message also crosses the kernel's socket buffers. On the
// loopback, no packet leaves the machine. The cases' names and labels say
// "loopback". Their numbers are those of the kernel's TCP path alone. They
// bound a real link's throughput from above, and its round trip from
// below. benchmarks/README.md tells how to measure two machines.
//
// Each throughput iteration sends a batch of messages of at least
// kBatchBytes. The batch is one message when that message is larger. The
// iteration ends once the peer has received the whole batch. It thus times
// what arrived, not what waits in a buffer. A thread of the case's own
// drains the peer, or echoes each message back for a round trip. The cases
// thus run on wall-clock time.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "micro.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/tcp_transport.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// What a case's connection runs over.
enum class Medium : std::uint8_t {
  // Queues of bytes in the process.
  kMemory,
  // TCP between two sockets of this machine.
  kLoopback,
};

// How long the case waits for the loopback's handshake.
constexpr std::chrono::seconds kHandshakeWait{10};
// How long one Receive waits before it looks again. A transport in memory
// never waits.
constexpr std::chrono::milliseconds kPoll{100};
// The least bytes that one throughput iteration sends. Messages of 64 B
// are then many enough that the wait for the last of them weighs little.
constexpr base::quantity::Bytes kBatchBytes = 4U * base::quantity::kMiB;
// The most round trips that a case keeps for its percentiles. The case
// allocates them before its loop. It times later round trips but does not
// keep them.
constexpr std::size_t kMaxTrips = std::size_t{1} << 20U;

// The two ends of one connection, and what keeps them open.
struct Ends {
  // The end that a case sends from: a render node's connection.
  std::unique_ptr<Connection> own;
  // The end that drains or echoes: the coordinator node's.
  std::unique_ptr<Connection> peer;
  // Over TCP, the listener and both Links. The Links no longer hold the
  // connection that the case uses.
  std::unique_ptr<TcpListener> listener;
  std::optional<Link> render_node;
  std::optional<Link> coordinator_node;
};

// Opens a connection over `medium`. In memory, the connection is a bare
// pair. Over the loopback, it is the connection of a render node's Link,
// with its handshake.
std::expected<Ends, Error> Open(Medium medium) {
  Ends ends;
  if (medium == Medium::kMemory) {
    ConnectionPair pair = MakeConnectionPair();
    ends.own = std::move(pair.render_node);
    ends.peer = std::move(pair.coordinator_node);
    return ends;
  }
  auto listener = TcpListener::Open({.address = kLoopback, .port = kAnyPort});
  if (!listener.has_value()) {
    return std::unexpected(listener.error());
  }
  ends.listener = std::move(*listener);
  const base::identity::Port port = ends.listener->port();
  auto dialed = std::async(std::launch::async, [port] {
    TcpDialer dialer(base::identity::HostName("benchmark"));
    return dialer.Connect({.address = kLoopback, .port = port});
  });
  auto accepted = ends.listener->Accept(kHandshakeWait);
  auto render_node = dialed.get();
  if (!render_node.has_value()) {
    return std::unexpected(render_node.error());
  }
  if (!accepted.has_value()) {
    return std::unexpected(accepted.error());
  }
  if (!accepted->has_value()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable, "the loopback handshake timed out"));
  }
  ends.render_node = std::move(*render_node);
  ends.coordinator_node = std::move(**accepted);
  ends.own = std::move(ends.render_node->control);
  ends.peer = std::move(ends.coordinator_node->control);
  return ends;
}

// Waits as long as it takes for the next message of `connection`, or for
// its end.
std::expected<Received, Error> Await(Connection& connection) {
  for (;;) {
    auto received = connection.Receive(kPoll);
    if (!received.has_value() || received->status != ReceiveStatus::kTimedOut) {
      return received;
    }
    std::this_thread::yield();
  }
}

// Labels a case run over `medium`, so loopback numbers say what they are.
void Label(benchmark::State& state, Medium medium) {
  state.SetLabel(medium == Medium::kMemory ? "in memory" : "loopback");
}

// Measures the bytes per second of a stream of messages, in one direction.
// Each iteration sends a batch and waits until the peer has received it.
// The file's description tells why.
void BM_Throughput(benchmark::State& state, Medium medium) {
  const auto size = static_cast<std::uint64_t>(state.range(0));
  auto ends = Open(medium);
  if (!ends.has_value()) {
    state.SkipWithError(std::string(ends.error().message()));
    return;
  }
  const std::vector<std::byte> payload(static_cast<std::size_t>(size));
  const std::uint64_t batch =
      std::max<std::uint64_t>(1, kBatchBytes.Value() / size);
  // The drain counts, and the sender reads. Release and acquire order the
  // count after the message it counts.
  std::atomic<std::uint64_t> received{0};
  std::atomic<bool> failed{false};
  std::jthread drain([&peer = *ends->peer, &received, &failed] {
    for (;;) {
      const auto message = Await(peer);
      // After an error or a close, no more messages come. The sender must
      // stop waiting for them. The sender's own Close after the loop ends
      // here too, when nobody waits any more.
      if (!message.has_value() || message->status != ReceiveStatus::kMessage) {
        failed.store(true, std::memory_order_release);
        return;
      }
      received.fetch_add(1, std::memory_order_release);
    }
  });
  // The messages that left. A failed send ends the case, so the sender
  // never waits on the drain for a message that was not sent.
  std::uint64_t sent = 0;
  bool sending = true;
  for (auto _ : state) {
    for (std::uint64_t message = 0; message < batch; ++message) {
      if (!ends->own->Send(MessageKind::kFilmChunk, payload).has_value()) {
        state.SkipWithError("a send failed");
        sending = false;
        break;
      }
      ++sent;
    }
    if (!sending) {
      break;
    }
    while (received.load(std::memory_order_acquire) < sent &&
           !failed.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    if (failed.load(std::memory_order_acquire)) {
      state.SkipWithError("a receive failed");
      break;
    }
  }
  ends->own->Close();
  drain.join();
  state.SetBytesProcessed(static_cast<std::int64_t>(sent * size));
  state.counters["messages_per_iteration"] =
      benchmark::Counter(static_cast<double>(batch));
  Label(state, medium);
}

// Measures the time of a message there and back: its median and 99th
// percentile, in microseconds. The file's description tells why.
void BM_RoundTrip(benchmark::State& state, Medium medium) {
  const auto size = static_cast<std::uint64_t>(state.range(0));
  auto ends = Open(medium);
  if (!ends.has_value()) {
    state.SkipWithError(std::string(ends.error().message()));
    return;
  }
  const std::vector<std::byte> payload(static_cast<std::size_t>(size));
  // The echo sends each message back as it came, viewed in place. The
  // payload is valid until the next Receive, after the Send.
  std::jthread echo([&peer = *ends->peer] {
    for (;;) {
      const auto message = Await(peer);
      if (!message.has_value() || message->status != ReceiveStatus::kMessage ||
          !peer.Send(MessageKind::kFilmChunk, message->payload).has_value()) {
        return;
      }
    }
  });
  std::vector<double> trips;
  trips.reserve(kMaxTrips);
  for (auto _ : state) {
    const auto start = std::chrono::steady_clock::now();
    if (!ends->own->Send(MessageKind::kFilmChunk, payload).has_value()) {
      state.SkipWithError("a send failed");
      break;
    }
    const auto back = Await(*ends->own);
    if (!back.has_value() || back->status != ReceiveStatus::kMessage) {
      state.SkipWithError("the echo did not come back");
      break;
    }
    const std::chrono::duration<double, std::micro> trip =
        std::chrono::steady_clock::now() - start;
    if (trips.size() < kMaxTrips) {
      trips.push_back(trip.count());
    }
  }
  ends->own->Close();
  ends->peer->Close();
  echo.join();
  state.SetBytesProcessed(static_cast<std::int64_t>(
      2 * size * static_cast<std::uint64_t>(state.iterations())));
  state.counters["p50_us"] = benchmark::Counter(bench::Quantile(trips, 0.5));
  state.counters["p99_us"] = benchmark::Counter(bench::Quantile(trips, 0.99));
  Label(state, medium);
}

// Applies the payload sizes: from 64 B to 1 MiB, each 16 times the one
// before. 1 MiB is the largest that a message carries (kSmallPayloadBytes).
// A partial film crosses in chunks of a quarter of that.
void Sizes(benchmark::Benchmark* benchmark) {
  benchmark->RangeMultiplier(16)
      ->Range(64, static_cast<std::int64_t>(kSmallPayloadBytes))
      ->ArgName("bytes")
      ->UseRealTime()
      ->Apply(bench::Micro);
}

BENCHMARK_CAPTURE(BM_Throughput, memory, Medium::kMemory)->Apply(Sizes);
BENCHMARK_CAPTURE(BM_Throughput, loopback, Medium::kLoopback)->Apply(Sizes);
BENCHMARK_CAPTURE(BM_RoundTrip, memory, Medium::kMemory)->Apply(Sizes);
BENCHMARK_CAPTURE(BM_RoundTrip, loopback, Medium::kLoopback)->Apply(Sizes);

}  // namespace
}  // namespace umbra::network::transport
