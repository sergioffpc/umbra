// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The relay of a played link. link_emulator.h says what the relay does and
// what it leaves out. This file holds its two pieces: the budget that keeps
// the reader to the link's rate, and the pump that carries one direction.

#include "link_emulator.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/byte_rate.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::network::service {
namespace {

using base::core::Error;
using base::core::ErrorCode;
using base::quantity::Bytes;
using base::quantity::BytesPerSecond;
using Clock = std::chrono::steady_clock;

// The least bytes that the reader waits to have in its budget before it
// reads. Fewer would cost a system call for a few bytes on a fast link.
constexpr Bytes kLeastRead = 4U * base::quantity::kKiB;
// The longest that the budget saves up on an idle link: a millisecond of it,
// or LinkEmulator::kBurst on a slow link.
constexpr std::chrono::milliseconds kSaving{1};

// A socket, closed when it goes.
class Socket {
 public:
  // Owns `handle`, or nothing when it is negative.
  explicit Socket(int handle) : handle_(handle) {}
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  Socket(Socket&&) = delete;
  Socket& operator=(Socket&&) = delete;
  ~Socket() {
    if (handle_ >= 0) {
      close(handle_);
    }
  }

  // The socket, still owned; negative for none.
  [[nodiscard]] int get() const { return handle_; }
  // Gives up the socket, unclosed.
  [[nodiscard]] int release() { return std::exchange(handle_, -1); }

 private:
  int handle_;
};

// The error of a socket call named `call` that failed with `error`.
Error SocketError(std::string_view call, int error) {
  return Error(ErrorCode::kUnavailable,
               std::format("the link emulator's {} failed: {}", call,
                           std::generic_category().message(error)));
}

// The address of `port` on the loopback, as the socket calls take it.
sockaddr_in LoopbackAt(base::identity::Port port) {
  constexpr std::array<std::uint8_t, 4> kLoopback{127, 0, 0, 1};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(std::to_underlying(port));
  // The octets in the order written are the address in network byte order.
  address.sin_addr.s_addr = std::bit_cast<in_addr_t>(kLoopback);
  return address;
}

// Sizes the receive buffer of `socket` to the link's queue. A socket that
// accept gives takes the size of the socket that listens. Returns whether
// the system took it.
bool HasQueue(int socket) {
  const int size = static_cast<int>(LinkEmulator::kQueue.Value());
  return setsockopt(socket, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size)) == 0;
}

// A socket connected to `port` on the loopback, with the link's queue.
// Negative when the system refuses.
int Connect(base::identity::Port port) {
  Socket socket(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  if (socket.get() < 0 || !HasQueue(socket.get())) {
    return -1;
  }
  const sockaddr_in address = LoopbackAt(port);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets
  // API takes every address family's address as a sockaddr.
  if (connect(socket.get(), reinterpret_cast<const sockaddr*>(&address),
              sizeof(address)) != 0) {
    return -1;
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  return socket.release();
}

// Writes all of `bytes` to `socket`. Returns whether it could.
bool HasSentAll(int socket, std::span<const std::byte> bytes) {
  while (!bytes.empty()) {
    const auto sent = send(socket, bytes.data(), bytes.size(), MSG_NOSIGNAL);
    if (sent < 0 && errno == EINTR) {
      continue;
    }
    if (sent <= 0) {
      return false;
    }
    bytes = bytes.subspan(static_cast<std::size_t>(sent));
  }
  return true;
}

// The bytes that the link may carry now. They grow with time, at the link's
// rate, up to a most, and each read spends them.
//
// The budget keeps no count of bytes. It keeps the moment at which it was, or
// will be, empty. Its bytes now are what the link carries from that moment to
// now. A read pushes that moment later by the time the link takes for the
// bytes read. So time slices too short to earn a whole byte lose nothing.
class Budget {
 public:
  // An idle budget of `rate`, full, that holds `most` bytes at most.
  Budget(BytesPerSecond rate, Bytes most)
      : rate_(rate), most_(most), empty_(Clock::now() - TimeOf(most)) {}

  // Waits until the budget holds `least` bytes, and gives what it holds.
  [[nodiscard]] Bytes Await(Bytes least) const {
    for (;;) {
      const Bytes held = Held();
      if (held >= least) {
        return held;
      }
      std::this_thread::sleep_for(TimeOf(least - held));
    }
  }

  // Spends `bytes`, which were read.
  void Spend(Bytes bytes) {
    empty_ = std::max(empty_, Clock::now() - TimeOf(most_)) + TimeOf(bytes);
  }

 private:
  // The bytes the budget holds now.
  [[nodiscard]] Bytes Held() const {
    const auto now = Clock::now();
    if (now <= empty_) {
      return Bytes();
    }
    return std::min(most_, base::quantity::BytesIn(rate_, now - empty_));
  }

  // The time the link takes to carry `bytes`.
  [[nodiscard]] std::chrono::nanoseconds TimeOf(Bytes bytes) const {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::duration<double>(static_cast<double>(bytes.Value()) /
                                      static_cast<double>(rate_.Value())));
  }

  BytesPerSecond rate_;
  Bytes most_;
  // When the budget is, or was, empty.
  Clock::time_point empty_;
};

// One direction of the link: it carries the bytes that arrive at the socket
// `from` to the socket `to`. A reader thread takes them at the link's rate,
// into the delay line, and a writer thread writes each to `to` once it has
// crossed.
class Pump {
 public:
  // Carries `from` to `to` over a link of `shape`. Both sockets outlive the
  // pump.
  Pump(int from, int to, LinkShape shape)
      : from_(from),
        to_(to),
        shape_(shape),
        burst_(std::max(LinkEmulator::kBurst,
                        base::quantity::BytesIn(shape.rate, kSaving))),
        room_(base::quantity::BytesIn(shape.rate, shape.round_trip / 2) +
              2U * burst_),
        reader_([this] { Read(); }),
        writer_([this] { Write(); }) {}
  Pump(const Pump&) = delete;
  Pump& operator=(const Pump&) = delete;
  Pump(Pump&&) = delete;
  Pump& operator=(Pump&&) = delete;
  // Stops both threads. Shutting the sockets wakes a thread blocked on one.
  ~Pump() UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      flow_ = Flow::kStopping;
    }
    changed_.notify_all();
    shutdown(from_, SHUT_RDWR);
    shutdown(to_, SHUT_RDWR);
  }

 private:
  // Bytes on their way, and when they come out of the link. No bytes mean
  // that the sender closed its side.
  struct Burst {
    Clock::time_point due;
    std::vector<std::byte> bytes;
  };

  // How the bytes flow.
  enum class Flow : std::uint8_t {
    // From `from_` to `to_`.
    kFlowing,
    // `to_` has failed: its end closed. The reader still takes what comes
    // from `from_`, and drops it, as a link drops what it can no longer
    // deliver. So the sender never waits for room that never comes, and
    // finds the end closed from the other direction.
    kBroken,
    // The pump is being destroyed. Its threads stop.
    kStopping,
  };

  // The reader's thread: takes the bytes from `from_` as the budget allows,
  // and puts them in the delay line.
  void Read() UMBRA_EXCLUDES(mutex_) {
    Budget budget(shape_.rate, burst_);
    for (;;) {
      // The socket holds kQueue at most, so a read takes no more.
      std::vector<std::byte> bytes(
          std::min(budget.Await(kLeastRead), LinkEmulator::kQueue).Value());
      const auto read = recv(from_, bytes.data(), bytes.size(), 0);
      if (read < 0 && errno == EINTR) {
        continue;
      }
      if (read <= 0) {
        Put({.due = Clock::now(), .bytes = {}});
        return;
      }
      bytes.resize(static_cast<std::size_t>(read));
      budget.Spend(Bytes(bytes.size()));
      if (!HasRoom()) {
        return;
      }
      Put({.due = Clock::now() + (shape_.round_trip / 2),
           .bytes = std::move(bytes)});
    }
  }

  // The writer's thread: writes each burst to `to_` once it is due. At the
  // sender's end of the stream, it ends the stream at `to_` as well. When
  // `to_` fails, the flow is broken.
  void Write() UMBRA_EXCLUDES(mutex_) {
    for (;;) {
      std::optional<Burst> burst = Take();
      if (!burst.has_value()) {
        return;
      }
      std::this_thread::sleep_until(burst->due);
      if (burst->bytes.empty()) {
        shutdown(to_, SHUT_WR);
        return;
      }
      if (!HasSentAll(to_, burst->bytes)) {
        Break();
        return;
      }
      Release(Bytes(burst->bytes.size()));
    }
  }

  // Waits until the delay line has room for a burst. Returns false when
  // the pump stops first.
  bool HasRoom() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    while (held_ > room_ && flow_ == Flow::kFlowing) {
      changed_.wait(mutex_);
    }
    return flow_ != Flow::kStopping;
  }

  // Breaks the flow: drops what the delay line holds, and what comes later.
  void Break() UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      if (flow_ == Flow::kFlowing) {
        flow_ = Flow::kBroken;
      }
      line_.clear();
      held_ = Bytes();
    }
    changed_.notify_all();
  }

  // Puts `burst` at the end of the delay line, unless the flow is broken.
  void Put(Burst burst) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      if (flow_ != Flow::kFlowing) {
        return;
      }
      held_ += Bytes(burst.bytes.size());
      line_.push_back(std::move(burst));
    }
    changed_.notify_all();
  }

  // Takes the first burst of the delay line, once there is one. None when
  // the flow breaks or the pump stops first.
  std::optional<Burst> Take() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    while (line_.empty() && flow_ == Flow::kFlowing) {
      changed_.wait(mutex_);
    }
    if (flow_ != Flow::kFlowing) {
      return std::nullopt;
    }
    Burst burst = std::move(line_.front());
    line_.pop_front();
    return burst;
  }

  // Counts `bytes`, written, out of the delay line.
  void Release(Bytes bytes) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      held_ -= bytes;
    }
    changed_.notify_all();
  }

  int from_;
  int to_;
  LinkShape shape_;
  // The most that the budget saves up.
  Bytes burst_;
  // The most that the delay line holds: what crosses in half a round trip,
  // and a little more.
  Bytes room_;
  // Guards what follows.
  std::mutex mutex_;
  // Signalled when the delay line changes, or the pump stops. It waits on
  // mutex_ itself.
  std::condition_variable_any changed_;
  std::deque<Burst> line_ UMBRA_GUARDED_BY(mutex_);
  // The bytes in line_.
  Bytes held_ UMBRA_GUARDED_BY(mutex_);
  // See Flow.
  Flow flow_ UMBRA_GUARDED_BY(mutex_) = Flow::kFlowing;
  // The threads. They are the last members, so they start once the rest is
  // made.
  std::jthread reader_;
  std::jthread writer_;
};

}  // namespace

std::expected<std::unique_ptr<LinkEmulator>, Error> LinkEmulator::Open(
    base::identity::Port target, LinkShape shape) {
  Socket listening(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
  if (listening.get() < 0) {
    return std::unexpected(SocketError("socket", errno));
  }
  if (!HasQueue(listening.get())) {
    return std::unexpected(SocketError("setsockopt", errno));
  }
  sockaddr_in address = LoopbackAt(base::identity::Port{0});
  socklen_t length = sizeof(address);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets
  // API takes every address family's address as a sockaddr.
  if (bind(listening.get(), reinterpret_cast<const sockaddr*>(&address),
           length) != 0 ||
      listen(listening.get(), 1) != 0 ||
      getsockname(listening.get(), reinterpret_cast<sockaddr*>(&address),
                  &length) != 0) {
    return std::unexpected(SocketError("listen", errno));
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  const base::identity::Port port{ntohs(address.sin_port)};
  return std::make_unique<LinkEmulator>(Key(), listening.release(), port,
                                        target, shape);
}

LinkEmulator::LinkEmulator(Key /*key*/, int listening,
                           base::identity::Port port,
                           base::identity::Port target, LinkShape shape)
    : listening_(listening),
      port_(port),
      target_(target),
      shape_(shape),
      serving_([this](const std::stop_token& stop) { Serve(stop); }) {}

LinkEmulator::~LinkEmulator() {
  serving_.request_stop();
  // Wakes an accept that still waits.
  shutdown(listening_, SHUT_RDWR);
  serving_.join();
  close(listening_);
}

void LinkEmulator::Serve(const std::stop_token& stop) const {
  const Socket near(accept4(listening_, nullptr, nullptr, SOCK_CLOEXEC));
  if (near.get() < 0) {
    return;
  }
  const Socket far(Connect(target_));
  if (far.get() < 0) {
    return;
  }
  const Pump up(near.get(), far.get(), shape_);
  const Pump down(far.get(), near.get(), shape_);
  std::mutex waiting;
  std::condition_variable_any stopped;
  std::unique_lock lock(waiting);
  stopped.wait(lock, stop, [] { return false; });
}

}  // namespace umbra::network::service
