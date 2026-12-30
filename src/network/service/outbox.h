// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The outbox: a queue of messages, and one thread that sends them. A render
// node sends its messages to the coordinator node through it. This file owns
// what an outbox is, and why small messages go between the pieces of a large
// one.
//
// The problem of waiting. To send a message, a thread hands its bytes to the
// operating system. The system keeps them in a buffer until the network has
// carried them. When the buffer is full, the thread has to wait for room. On a
// slow network that takes long, and when the other end stops reading, there may
// never be room. A device asks for more passes between two batches, on its own
// thread (include/umbra/contract/film/host_film.h). If that thread waited for
// the network, the device would render nothing.
//
// The solution. A thread that has something to say posts it: it puts the
// message in the queue, and goes on at once. The outbox's own thread takes the
// messages out in order, and sends them. If the network stalls, only that
// thread waits.
//
// The problem of size. A render node sends two sizes of message over its one
// connection:
//
// - Small ones: requests for passes, heartbeats, commits, and requests to send
//   a film.
// - Partial films, the pixels that its devices rendered. A film holds the
//   image tiles of its zones (include/umbra/contract/film/zone_pixels.h). At
//   48 bytes per pixel, a film of a quarter of a 4K image has 100 MB. A
//   network of 1 Gbit/s carries it in 0.8 s.
//
// If a film were one message, a small message behind it would wait those 0.8 s.
// The devices would run out of passes, since the request for more is stuck. And
// the coordinator node hears a message only once it is whole. On a network that
// needs longer than kSilence for the film, it would hear nothing for that long,
// and hold the render node lost (include/umbra/network/protocol/liveness.h).
//
// The solution. A film goes as a header and many chunks, each a message of at
// most 256 KiB (include/umbra/network/protocol/protocol.h). At 1 Gbit/s, one
// chunk takes 2 ms. Before each of the film's messages, all that was posted by
// then goes first. Here a request and a heartbeat are posted while chunk 1
// goes:
//
//   time     ───────────────────────────────────────────────────▶
//   posted              request  beat
//                          ▼      ▼
//   sent     │ header │ chunk 1     │ request │ beat │ chunk 2 │ …
//
// So a small message waits for one chunk, not for the film. And a film always
// moves on: what is posted after a chunk's turn has come waits for the next
// one.
//
// That holds only if the chunks wait here, and not in the operating system.
// A chunk that the system has taken is out of the outbox's hands, and
// whatever is sent next goes behind it. So the connection's socket takes at
// most about one chunk more than it has sent
// (include/umbra/network/transport/tcp_transport.h). The film's thread waits
// for room before it hands over the next chunk, and what is posted meanwhile
// goes first.
//
// The films are sent by a thread of their own, the films' thread of
// src/network/service/frame_feeds.h. It may wait for the network, as no device
// waits for it.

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
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// A render node's sends on its connection: one film at a time, with small
// messages between the film's messages. Any thread may Post. One thread alone
// sends the films.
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
  // Sends what is still posted, then stops the outbox's thread. If the
  // connection has failed, each send fails at once. If the connection is open
  // and its peer reads nothing, the last send may never end, and the destructor
  // waits with it. So before the outbox goes, the connection is closed, or its
  // peer reads.
  ~Outbox() UMBRA_EXCLUDES(mutex_);

  // A message to send: a function that sends it on the connection it is given.
  // It fails as Connection::Send does.
  using Message = std::function<std::expected<void, base::core::Error>(
      transport::Connection&)>;

  // Has the outbox's thread send `message`, and returns at once. The message
  // goes after those posted before it, and before the next message of a film
  // going out. If the send fails, the connection has failed. The thread that
  // receives finds that out, so the outbox only logs it, at debug.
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
