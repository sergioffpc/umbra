// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The outbox: a queue of messages, and one thread that sends them. Both ends
// of a connection send through one: a render node to its coordinator node, and
// the coordinator node to each of its render nodes. So neither waits for the
// network on a thread that has other work. This file owns what an outbox is,
// why small messages go between the pieces of a large one, and why a send that
// no longer moves ends its connection.
//
// The problem of waiting. To send a message, a thread hands its bytes to the
// operating system. The system keeps them in a buffer until the network has
// carried them. When the buffer is full, the thread has to wait for room. On a
// slow network that takes long, and when the other end stops reading, there may
// never be room (include/umbra/network/protocol/liveness.h). Two threads must
// not wait there:
//
// - A device of a render node asks for more passes between two batches, on its
//   own thread (include/umbra/contract/film/host_film.h). If that thread waited
//   for the network, the device would render nothing.
// - The coordinator node's thread answers every render node. If it waited for
//   one of them, it would answer no other.
//
// The solution. A thread that has something to say posts it: it puts the
// message in the queue, and goes on at once. The outbox's own thread takes the
// messages out in order, and sends them. If the network stalls, only that
// thread waits.
//
// One outbox per connection. The coordinator node has an outbox, and so a
// thread, for each render node. A render node can stop reading while its
// heartbeats still come, since another of its threads sends them. With one
// thread for all, the sends to the others would wait behind the one that is
// stuck. After 5 s without a heartbeat, all of them would hold the coordinator
// node lost. With an outbox each, render nodes 1 and 3 get all their messages
// on time:
//
//   coordinator node's thread ─┐      ┌─▶ outbox 1 ─▶ render node 1
//                              ├─post─┼─▶ outbox 2 ─▶ render node 2, stuck
//   heartbeat thread ──────────┘      └─▶ outbox 3 ─▶ render node 3
//
// Films, and the problem of size. A render node sends two sizes of message
// over its one connection:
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
// and hold the render node lost.
//
// So a film goes as a header and many chunks, each a message of at most
// 256 KiB (include/umbra/network/protocol/protocol.h). At 1 Gbit/s, one chunk
// takes 2 ms. Before each of the film's messages, all that was posted by then
// goes first. Here a request and a heartbeat are posted while chunk 1 goes:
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
//
// The watch, and the way out. Render node 2 of the drawing must not stay stuck
// forever, and its outbox's thread cannot help: it waits in the send. The
// coordinator node's way out is to lose the render node: it forgets it, and
// gives its work to the others. So its outboxes are watched. A watched outbox
// is one whose owner loses the other end once a send to it fails or no longer
// moves. A watched outbox does three things that an unwatched one does not,
// and the three go together, since each is a step of that loss:
//
// 1. It finds a send that no longer moves. Another thread, the send watch
//    (src/coordinator/run/members.h), calls Watch on each outbox ten times per
//    second. Watch looks at the messages posted, and at how many bytes the
//    connection has written. It does not look at a film's messages. When a
//    posted message has been waiting to go for more than 5 s with no byte
//    written, the outbox closes its connection (protocol::ProgressWatch). The
//    send under way then fails.
// 2. It closes its connection when the send of a posted message fails. Some
//    failures leave a connection open, and the owner must not go on with a
//    render node that missed a message.
// 3. It keeps why it closed the connection, before it closes it (WhyClosed).
//    The owner finds the connection closed when it next reads it, and asks
//    the outbox why, to say it in the log.
//
// An outbox that is not watched only logs a failed send. A render node needs
// no watch for its own way out: the thread that receives finds the connection
// failed, or hears nothing of the coordinator node for more than 5 s, and
// leaves the run.
//
// What is left as the outbox goes. A render node posts its leave last, just
// before its run ends, so its outbox sends what is still in the queue before
// it stops. The coordinator node lets go of a render node by closing its
// connection. What is left for that render node could only fail, so its
// outbox drops it.
//
// The options. The two ends ask different things of their outbox
// (OutboxOptions):
//
//   option            a render node's outbox    an outbox of the coordinator
//                                               node
//   films             between what is posted    none
//   its sends         not watched               watched
//   what is left as   is sent                   is dropped
//   the outbox goes

#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

// What an end of a connection asks of its outbox, as the file's description
// says.
struct OutboxOptions {
  // Whether films go out through the outbox.
  enum class Films : std::uint8_t {
    // None: the outbox sends what is posted, and nothing else.
    kNone,
    // One thread sends films through the outbox, a message at a time, with
    // what is posted between two of them (Outbox::SendFilm).
    kBetweenPosts,
  };

  // Whether the outbox is watched: whether its owner loses the other end once
  // a send to it fails or no longer moves. "The watch, and the way out", in
  // the file's description, says what a watched outbox does.
  enum class Sends : std::uint8_t {
    // The outbox only logs a failed send, and Outbox::Watch does nothing.
    kUnwatched,
    // The outbox closes its connection once the send of a posted message
    // fails, or no longer moves, and keeps why.
    kWatched,
  };

  // What the outbox does, as it is destroyed, with the messages that are
  // still in its queue.
  enum class AtEnd : std::uint8_t {
    // It sends them, then stops.
    kSendsPosted,
    // It drops them, and stops once the send under way ends.
    kDropsPosted,
  };

  // How the log names the other end of the connection: "the coordinator node",
  // or "render node 2 (render-02)".
  std::string peer;
  // See Films.
  Films films = Films::kNone;
  // See Sends.
  Sends sends = Sends::kUnwatched;
  // See AtEnd.
  AtEnd at_end = AtEnd::kSendsPosted;
};

// The sends of one end on its connection, as the file's description says.
// Every method is thread-safe, except that one thread alone sends the films.
// The messages posted leave in the order in which they are posted, one whole
// message at a time.
class Outbox {
 public:
  // Sends on `connection`, as `options` say. A watched outbox times its sends
  // on `clock`. Both outlive the outbox. Starts now the thread that sends the
  // posted messages.
  Outbox(transport::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS,
         const protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
         OutboxOptions options);

  Outbox(const Outbox&) = delete;
  Outbox& operator=(const Outbox&) = delete;
  Outbox(Outbox&&) = delete;
  Outbox& operator=(Outbox&&) = delete;
  // Stops the outbox's thread, once it has sent what is still posted
  // (OutboxOptions::AtEnd::kSendsPosted), or once the send under way ends
  // (OutboxOptions::AtEnd::kDropsPosted). If the connection has failed, each
  // send fails at once. If the connection is open and its peer reads nothing, a
  // send may never end, and the destructor waits with it. So before the outbox
  // goes, the connection is closed, or its peer reads.
  ~Outbox() UMBRA_EXCLUDES(mutex_);

  // A message to send: a function that sends it on the connection it is given.
  // It fails as Connection::Send does.
  using Message = std::function<std::expected<void, base::core::Error>(
      transport::Connection&)>;

  // Has the outbox's thread send `message`, and returns at once. The message
  // goes after those posted before it, and before the next message of a film
  // going out. When the send fails, the outbox logs it, at debug. A watched
  // outbox then also closes the connection, and WhyClosed says why.
  void Post(Message message) UMBRA_EXCLUDES(mutex_);

  // Waits until every message posted so far has gone, or failed. When a send
  // is stuck, the Watch of a watched outbox ends the wait.
  void AwaitSent() UMBRA_EXCLUDES(mutex_);

  // Whether every message posted so far has gone, or failed. Unlike
  // AwaitSent, it never waits.
  [[nodiscard]] bool HasSent() const UMBRA_EXCLUDES(mutex_);

  // Sends `film` whole, and returns once all its messages are sent. Each
  // message goes after what was posted before it. Fails as Connection::Send
  // does. Only an outbox made for films sends one
  // (OutboxOptions::Films::kBetweenPosts).
  [[nodiscard]] std::expected<void, base::core::Error> SendFilm(
      protocol::FilmSender film) UMBRA_EXCLUDES(mutex_);

  // SendFilm, one step at a time:
  // 1. Begin starts sending `film`.
  // 2. SendNext waits for what was posted to go, then sends the film's next
  //    message. SendNext returns true once that message was the last.
  void Begin(protocol::FilmSender film);
  [[nodiscard]] std::expected<bool, base::core::Error> SendNext()
      UMBRA_EXCLUDES(mutex_);

  // Looks at the messages posted, and at how many bytes have left. Closes the
  // connection once a posted message has been waiting to go for more than
  // kSilence with no byte written (protocol::ProgressWatch). Another thread
  // than the outbox's calls it every so often. An outbox that is not watched
  // does nothing here.
  void Watch() UMBRA_EXCLUDES(mutex_);

  // Why the outbox closed the connection: a send failed, or did not move.
  // Empty while it has not, and always for an outbox that is not watched.
  [[nodiscard]] std::string WhyClosed() const UMBRA_EXCLUDES(mutex_);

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
  // Counts a posted message as sent, as its send ends, well or not.
  void CountSent() UMBRA_EXCLUDES(mutex_);
  // Closes the connection of a watched outbox after `failure`, the failed
  // send of a posted message. Keeps the first failure for WhyClosed.
  void CloseAfter(const base::core::Error& failure) UMBRA_EXCLUDES(mutex_);

  transport::Connection* connection_;
  // See OutboxOptions.
  std::string peer_;
  OutboxOptions::Films films_;
  OutboxOptions::Sends sends_;
  OutboxOptions::AtEnd at_end_;
  // The film going out, between Begin and its last message. Only the
  // thread that sends films touches it.
  std::optional<protocol::FilmSender> film_;
  // Guards what follows. Under it, Watch reads the connection's figures and
  // closes the connection. So this lock comes before the locks that a
  // transport takes to close (include/umbra/network/transport/connection.h).
  mutable std::mutex mutex_;
  // The messages posted and not yet taken by the outbox's thread, in
  // order.
  std::deque<Message> posted_ UMBRA_GUARDED_BY(mutex_);
  // How many messages have been posted since the outbox was made, and how
  // many of them the outbox is done with: sent, failed, or dropped. Before
  // each message of a film, the sent count must reach the posted count as it
  // stood. A posted message waits to go, or is going, while the two differ.
  transport::MessageCount posted_count_ UMBRA_GUARDED_BY(mutex_);
  transport::MessageCount sent_count_ UMBRA_GUARDED_BY(mutex_);
  // For how long nothing of the posted messages has moved, as of Watch's
  // last look. Only a watched outbox looks.
  protocol::ProgressWatch progress_ UMBRA_GUARDED_BY(mutex_);
  // See WhyClosed.
  std::string closed_ UMBRA_GUARDED_BY(mutex_);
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
