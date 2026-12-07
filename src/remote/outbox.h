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

#ifndef UMBRA_SRC_REMOTE_OUTBOX_H_
#define UMBRA_SRC_REMOTE_OUTBOX_H_

#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>

#include "umbra/cluster/connection.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/remote/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// A render node's sends on its connection, a film at a time, small messages
// between its chunks. Post is thread-safe; one thread sends the films.
class Outbox {
 public:
  // Sends what it is given on `connection`, which outlives it.
  explicit Outbox(
      cluster::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : connection_(&connection) {}

  // A message to send: it sends it on the connection it is given, and fails
  // as Connection::Send does.
  using Message =
      std::function<std::expected<void, core::Error>(cluster::Connection&)>;

  // Sends `message` at once when no film is going out, and fails as it
  // does; otherwise sends it before the film's next chunk, after those
  // posted before it, and succeeds: a failure then is the connection's,
  // which the film's next send finds.
  [[nodiscard]] std::expected<void, core::Error> Post(Message message)
      UMBRA_EXCLUDES(mutex_);

  // Sends `film` whole, and what is posted meanwhile between its messages;
  // returns once all are sent. Fails as Connection::Send does.
  [[nodiscard]] std::expected<void, core::Error> SendFilm(FilmSender film)
      UMBRA_EXCLUDES(mutex_);

  // SendFilm, a step at a time: Begin starts sending `film`, from now on
  // the posts wait for SendNext, which sends them, then the film's next
  // message, and gives true once that was its last.
  void Begin(FilmSender film) UMBRA_EXCLUDES(mutex_);
  [[nodiscard]] std::expected<bool, core::Error> SendNext()
      UMBRA_EXCLUDES(mutex_);

 private:
  // Whether a film is going out, during which posts wait.
  enum class Film : std::uint8_t { kNone, kGoing };

  // Sends what was posted, in order, until nothing is left, and then leaves
  // the film `then`: kNone once it is out, so that posts are sent at once.
  void SendPosted(Film then) UMBRA_EXCLUDES(mutex_);
  // The message posted first, taken from the queue; none when it is empty,
  // and the film is then left `then`.
  [[nodiscard]] std::optional<Message> TakePosted(Film then)
      UMBRA_EXCLUDES(mutex_);

  cluster::Connection* connection_;
  // The film going out, between Begin and its last message; only the
  // thread that sends films touches it.
  std::optional<FilmSender> film_;
  // Guards what follows.
  std::mutex mutex_;
  // See Film.
  Film film_state_ UMBRA_GUARDED_BY(mutex_) = Film::kNone;
  // The messages posted while a film goes out, in order.
  std::deque<Message> posted_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_SRC_REMOTE_OUTBOX_H_
