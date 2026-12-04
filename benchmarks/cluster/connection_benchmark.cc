// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Benchmarks of a cluster connection (see include/umbra/cluster/connection.h):
// how fast its messages cross, and how long one takes there and back, for
// payloads from 64 B, a block request's size, to 1 MiB, the largest a
// message carries, in memory and over TCP on the loopback.
//
// A distributed render moves two kinds of traffic. Its partial films, chunk
// after chunk, are large and one-way: what bounds them is throughput,
// the bytes per second a stream of messages sustains (BM_Throughput, its
// bytes_per_second). Its small messages, a block request and its block, wait
// for their answer: what bounds them is the round trip, the time from a send
// to the peer's reply (BM_RoundTrip, its p50_us and p99_us, the median and the
// 99th percentile of its iterations, in microseconds). A large round trip
// times both: two transfers back to back.
//
// The connection in memory (include/umbra/cluster/in_memory_transport.h)
// costs the framing, the copies into and out of its queue and the locks, with
// no kernel: what every message costs whatever the link. Over TCP each message
// also crosses the kernel's socket buffers. On the loopback ("loopback" in the
// cases' names and labels) no packet leaves the machine, so its numbers are
// those of the kernel's TCP path alone, an upper bound of a real link's
// throughput and a lower bound of its round trip; CONTRIBUTING.md tells how
// to measure two machines.
//
// Each throughput iteration sends a batch of messages of at least
// kBatchBytes, or one message when one is larger, and ends once the peer has
// received the whole batch, so that it times what arrived, not what waits in
// a buffer. A thread of the case's own drains the peer, or echoes each
// message back for a round trip, so the cases run on wall-clock time.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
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

#include "micro.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;

// What a case's connection runs over.
enum class Medium : std::uint8_t {
  // Queues of bytes in the process.
  kMemory,
  // TCP between two sockets of this machine.
  kLoopback,
};

// The loopback address, 127.0.0.1.
constexpr std::array<std::uint8_t, 4> kLoopbackAddress = {127, 0, 0, 1};
// How long the case waits for the loopback's handshake.
constexpr std::chrono::seconds kHandshakeWait{10};
// How long one Receive waits before it looks again; a transport in memory
// never waits.
constexpr std::chrono::milliseconds kPoll{100};
// The least bytes one throughput iteration sends: enough messages of 64 B
// that the per-iteration wait for the last of them weighs little.
constexpr std::uint64_t kBatchBytes = std::uint64_t{4} << 20U;
// The round trips a case keeps for its percentiles, allocated before its
// loop; later ones are timed but not kept.
constexpr std::size_t kMaxTrips = std::size_t{1} << 20U;

// The two ends of one connection, and what keeps them open.
struct Ends {
  // The end a case sends from, a render node's data connection.
  std::unique_ptr<Connection> own;
  // The end that drains or echoes, the coordinator's.
  std::unique_ptr<Connection> peer;
  // Over TCP, the listener and both Links' control connections, kept open
  // beside the data connections the case uses.
  std::unique_ptr<TcpListener> listener;
  std::optional<Link> render_node;
  std::optional<Link> coordinator;
};

// Opens a connection over `medium`: in memory, a bare pair; over the
// loopback, the data connection of a render node's Link, with its handshake.
std::expected<Ends, Error> Open(Medium medium) {
  Ends ends;
  if (medium == Medium::kMemory) {
    ConnectionPair pair = MakeConnectionPair();
    ends.own = std::move(pair.render_node);
    ends.peer = std::move(pair.coordinator);
    return ends;
  }
  auto listener = TcpListener::Open({.address = kLoopbackAddress, .port = 0});
  if (!listener.has_value()) {
    return std::unexpected(listener.error());
  }
  ends.listener = std::move(*listener);
  const std::uint16_t port = ends.listener->port();
  auto dialed = std::async(std::launch::async, [port] {
    TcpDialer dialer;
    return dialer.Connect({.address = kLoopbackAddress, .port = port});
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
  ends.coordinator = std::move(**accepted);
  ends.own = std::move(ends.render_node->data);
  ends.peer = std::move(ends.coordinator->data);
  return ends;
}

// The next message of `connection`, or its end: waits as long as it takes.
std::expected<Received, Error> Await(Connection& connection) {
  for (;;) {
    auto received = connection.Receive(kPoll);
    if (!received.has_value() || received->status != ReceiveStatus::kTimedOut) {
      return received;
    }
    std::this_thread::yield();
  }
}

// Labels a case run over `medium`, so that loopback numbers say what they are.
void Label(benchmark::State& state, Medium medium) {
  state.SetLabel(medium == Medium::kMemory ? "in memory" : "loopback");
}

// The bytes per second of a stream of messages; see the file.
void BM_Throughput(benchmark::State& state, Medium medium) {
  const auto size = static_cast<std::uint64_t>(state.range(0));
  auto ends = Open(medium);
  if (!ends.has_value()) {
    state.SkipWithError(std::string(ends.error().message()));
    return;
  }
  const std::vector<std::byte> payload(static_cast<std::size_t>(size));
  const std::uint64_t batch = std::max<std::uint64_t>(1, kBatchBytes / size);
  // Counted by the drain, read by the sender: release and acquire order the
  // count after the message it counts.
  std::atomic<std::uint64_t> received{0};
  std::atomic<bool> failed{false};
  std::jthread drain([&peer = *ends->peer, &received, &failed] {
    for (;;) {
      const auto message = Await(peer);
      // An error or a close: either way no more messages come, so the
      // sender must stop waiting for them. The sender's own Close after the
      // loop ends here too, when nobody waits any more.
      if (!message.has_value() || message->status != ReceiveStatus::kMessage) {
        failed.store(true, std::memory_order_release);
        return;
      }
      received.fetch_add(1, std::memory_order_release);
    }
  });
  // The messages that left: a failed send ends the case, so the drain is
  // never waited on for a message that was not sent.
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

// The time of a message there and back; see the file.
void BM_RoundTrip(benchmark::State& state, Medium medium) {
  const auto size = static_cast<std::uint64_t>(state.range(0));
  auto ends = Open(medium);
  if (!ends.has_value()) {
    state.SkipWithError(std::string(ends.error().message()));
    return;
  }
  const std::vector<std::byte> payload(static_cast<std::size_t>(size));
  // Sends each message back as it came, viewed in place: its payload is
  // valid until the next Receive, after the Send.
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

// Payloads from 64 B, each 16 times the one before, to 1 MiB, the largest
// a message carries (kSmallPayloadBytes): a partial film crosses in chunks
// of a quarter of that.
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
}  // namespace umbra::cluster
