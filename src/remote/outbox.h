// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a render node sends its coordinator, on its one connection: small
// messages (block requests, heartbeats, its commits and film requests) and
// partial films, which are large. A film goes out a message at a time, its
// header then its chunks (include/umbra/remote/protocol.h), and the small
// messages posted while it does go out between two of its chunks, so that
// none waits behind a whole film: a block request that waited for a film
// would leave the render node's devices without passes, and a heartbeat
// that did would make the coordinator take a render node that is sending
// for one it has lost.
//
//   film:     header   chunk 1          chunk 2   chunk 3
//   posted:           ▲ request ▲ beat
//   sent:     header   request beat chunk 1  chunk 2   chunk 3
//
// The small messages go out on the outbox's own thread, never on the
// thread that posts them. A device posts its block requests from its own
// thread, between two batches (include/umbra/device/host_film.h): a post
// that sent there would hold the device for as long as the connection
// takes to accept the message, and a stalled connection would stall the
// device. A post only queues the message, so a device waits on no send.

#ifndef UMBRA_SRC_REMOTE_OUTBOX_H_
#define UMBRA_SRC_REMOTE_OUTBOX_H_

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

#include "umbra/cluster/connection.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/remote/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// A render node's sends on its connection, a film at a time, small messages
// between its chunks. Post is thread-safe and sends nothing itself: a
// thread of the outbox's own sends what is posted, in order. One thread
// sends the films.
class Outbox {
 public:
  // Sends what it is given on `connection`, which outlives it, the
  // messages posted from a thread it starts now.
  explicit Outbox(
      cluster::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : connection_(&connection), sender_([this] { SendPosted(); }) {}

  Outbox(const Outbox&) = delete;
  Outbox& operator=(const Outbox&) = delete;
  Outbox(Outbox&&) = delete;
  Outbox& operator=(Outbox&&) = delete;
  // Sends what is still posted, then stops its thread: a message posted
  // goes out, unless the connection fails, which then fails it at once.
  // A send stalled on a connection nobody closes stalls it too, so the
  // connection is closed, or its peer reads, before it goes.
  ~Outbox() UMBRA_EXCLUDES(mutex_);

  // A message to send: it sends it on the connection it is given, and fails
  // as Connection::Send does.
  using Message =
      std::function<std::expected<void, core::Error>(cluster::Connection&)>;

  // Has the outbox's thread send `message`, after those posted before it,
  // and before the next message of a film going out; returns at once. A
  // message that fails is the connection's failure, which the thread that
  // receives finds; it is logged at debug only.
  void Post(Message message) UMBRA_EXCLUDES(mutex_);

  // Sends `film` whole, each of its messages after what was posted before
  // it; returns once all are sent. Fails as Connection::Send does.
  [[nodiscard]] std::expected<void, core::Error> SendFilm(FilmSender film)
      UMBRA_EXCLUDES(mutex_);

  // SendFilm, a step at a time: Begin starts sending `film`, and SendNext
  // waits for what was posted to go, then sends the film's next message,
  // and gives true once that was its last.
  void Begin(FilmSender film);
  [[nodiscard]] std::expected<bool, core::Error> SendNext()
      UMBRA_EXCLUDES(mutex_);

 private:
  // Whether the outbox is being destroyed, after which its thread stops
  // once nothing is left posted.
  enum class Stopping : std::uint8_t { kNo, kYes };

  // The outbox's thread: sends what is posted, in order, until it stops.
  void SendPosted() UMBRA_EXCLUDES(mutex_);
  // The message posted first, taken from the queue, once there is one;
  // none once the outbox stops with nothing left.
  [[nodiscard]] std::optional<Message> AwaitPosted() UMBRA_EXCLUDES(mutex_);
  // Waits until every message posted so far has gone.
  void AwaitSent() UMBRA_EXCLUDES(mutex_);

  cluster::Connection* connection_;
  // The film going out, between Begin and its last message; only the
  // thread that sends films touches it.
  std::optional<FilmSender> film_;
  // Guards what follows.
  std::mutex mutex_;
  // The messages posted and not yet taken by the outbox's thread, in
  // order.
  std::deque<Message> posted_ UMBRA_GUARDED_BY(mutex_);
  // The messages posted since the outbox was made, and those of them its
  // thread has sent, or failed to: a film waits for the second to reach
  // the first as it stood.
  std::uint64_t posted_count_ UMBRA_GUARDED_BY(mutex_) = 0;
  std::uint64_t sent_count_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See Stopping.
  Stopping stopping_ UMBRA_GUARDED_BY(mutex_) = Stopping::kNo;
  // Signalled when a message is posted or sent, or the outbox stops;
  // waits on mutex_ itself.
  std::condition_variable_any changed_;
  // The outbox's thread; last, so that it starts once the rest is made.
  std::jthread sender_;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_SRC_REMOTE_OUTBOX_H_
