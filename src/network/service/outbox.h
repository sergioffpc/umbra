// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The outbox sends what a render node sends its coordinator node, on its one
// connection. There are two sizes of message:
//
// - small messages: block requests, heartbeats, commits and film requests;
// - partial films, which are large.
//
// A film goes out one message at a time: its header, then its chunks
// (include/umbra/network/protocol/protocol.h). Small messages posted meanwhile
// go out between two of its chunks. So no small message waits behind a whole
// film. A block request that waited for a film would leave the render node's
// devices without passes. A heartbeat that waited would make the
// coordinator node take a render node that is sending for one it has lost.
//
//   film:     header   chunk 1          chunk 2   chunk 3
//   posted:           ▲ request ▲ beat
//   sent:     header   request beat chunk 1  chunk 2   chunk 3
//
// The small messages go out on the outbox's own thread, never on the
// thread that posts them. A device posts its block requests from its own
// thread, between two batches (include/umbra/contract/film/host_film.h). A post
// that sent there would hold the device until the connection accepts the
// message. A stalled connection would then stall the device. So a post only
// queues the message, and a device waits on no send.

#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// A render node's sends on its connection: one film at a time, with small
// messages between the film's chunks. Post is thread-safe and sends nothing
// itself. A thread of the outbox's own sends what is posted, in order. One
// other thread sends the films.
class Outbox {
 public:
  // Sends on `connection`, which outlives the outbox. Starts now the
  // thread that sends the posted messages.
  explicit Outbox(
      transport::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : connection_(&connection), sender_([this] { SendPosted(); }) {}

  Outbox(const Outbox&) = delete;
  Outbox& operator=(const Outbox&) = delete;
  Outbox(Outbox&&) = delete;
  Outbox& operator=(Outbox&&) = delete;
  // Sends what is still posted, then stops the outbox's thread. A posted
  // message goes out, unless the connection fails, which fails the send at
  // once. A send stalled on a connection that nobody closes stalls the
  // destructor too. So the connection is closed, or its peer reads, before
  // the outbox goes.
  ~Outbox() UMBRA_EXCLUDES(mutex_);

  // A message to send. It sends itself on the connection it is given, and
  // fails as Connection::Send does.
  using Message = std::function<std::expected<void, base::core::Error>(
      transport::Connection&)>;

  // Has the outbox's thread send `message`, and returns at once. The
  // message goes after those posted before it, and before the next message
  // of a film going out. A failed send is the connection's failure, which
  // the receiving thread finds. The outbox logs it at debug only.
  void Post(Message message) UMBRA_EXCLUDES(mutex_);

  // Sends `film` whole, and returns once all its messages are sent. Each
  // message goes after what was posted before it. Fails as Connection::Send
  // does.
  [[nodiscard]] std::expected<void, base::core::Error> SendFilm(
      protocol::FilmSender film) UMBRA_EXCLUDES(mutex_);

  // SendFilm, one step at a time:
  // 1. Begin starts sending `film`.
  // 2. SendNext waits for what was posted to go, then sends the film's next
  //    message. SendNext returns true once that message was the last.
  void Begin(protocol::FilmSender film);
  [[nodiscard]] std::expected<bool, base::core::Error> SendNext()
      UMBRA_EXCLUDES(mutex_);

 private:
  // Whether the outbox is being destroyed. Then its thread stops once
  // nothing is left posted.
  enum class Stopping : std::uint8_t { kNo, kYes };

  // The outbox's thread. Sends what is posted, in order, until the outbox
  // stops.
  void SendPosted() UMBRA_EXCLUDES(mutex_);
  // Waits for a message, and takes the first one posted from the queue.
  // Returns none once the outbox stops with nothing left.
  [[nodiscard]] std::optional<Message> AwaitPosted() UMBRA_EXCLUDES(mutex_);
  // Waits until every message posted so far has gone.
  void AwaitSent() UMBRA_EXCLUDES(mutex_);

  transport::Connection* connection_;
  // The film going out, between Begin and its last message. Only the
  // thread that sends films touches it.
  std::optional<protocol::FilmSender> film_;
  // Guards what follows.
  std::mutex mutex_;
  // The messages posted and not yet taken by the outbox's thread, in
  // order.
  std::deque<Message> posted_ UMBRA_GUARDED_BY(mutex_);
  // The messages posted since the outbox was made, and those of them that
  // its thread has sent or failed to send. Before each film message, the
  // sent count must reach the posted count as it stood.
  std::uint64_t posted_count_ UMBRA_GUARDED_BY(mutex_) = 0;
  std::uint64_t sent_count_ UMBRA_GUARDED_BY(mutex_) = 0;
  // See Stopping.
  Stopping stopping_ UMBRA_GUARDED_BY(mutex_) = Stopping::kNo;
  // Signalled when a message is posted or sent, or the outbox stops. It
  // waits on mutex_ itself.
  std::condition_variable_any changed_;
  // The outbox's thread. It is the last member, so it starts once the rest
  // is made.
  std::jthread sender_;
};

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
