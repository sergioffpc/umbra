// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the messages of one end leave on a thread of their own, how a film's
// messages take turns with them, and how a send that no longer moves ends its
// connection. include/umbra/network/service/outbox.h says why.
//
// Two numbers keep the order: how many messages have been posted, and how many
// of those have been sent. One lock guards both, and the queue.
//
// 1. A post adds the message to the queue, counts it as posted, and wakes the
//    outbox's thread. The thread that posts never touches the connection.
// 2. The outbox's thread takes the first message of the queue. It sends it
//    without the lock, so that others can post meanwhile. Then it counts it as
//    sent, even if the send failed. One thread sends them all, so they leave in
//    the order they were posted.
// 3. The films' thread sends a film's messages one by one. Before each, it
//    reads the posted count, and waits until the sent count has reached it:
//    a. So all that was posted before goes first.
//    b. The number it waits for stays the same while it waits. What is posted
//       meanwhile raises the posted count alone, and waits for the film's next
//       message. So a steady stream of posts cannot hold a film back.
//    c. The connection sends whole messages, one at a time. A post may be sent
//       just before or after a message of the film, and never in the middle of
//       one.
// 4. AwaitSent waits in the same way, for the posted count as it stood.
// 5. When the send of a posted message fails, a watched outbox keeps the
//    reason and closes the connection. Whoever reads the connection finds it
//    closed, and asks the outbox why. The messages posted after that fail too.
// 6. The Watch of a watched outbox asks the connection how many bytes it has
//    written. When a posted message has been waiting to go for more than
//    kSilence with no byte written, Watch keeps that reason first, and then
//    closes the connection. The send under way then fails. Its own reason is
//    not kept, since there is one already.
// 7. As the outbox is destroyed, its thread sends what is left in the queue,
//    then stops. An outbox that drops what is left empties the queue first,
//    and counts those messages as sent. Its thread then stops once the send
//    under way ends.

#include "umbra/network/service/outbox.h"

#include <deque>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/connection.h"

namespace umbra::network::service {

Outbox::Outbox(transport::Connection& connection, const protocol::Clock& clock,
               OutboxOptions options)
    : connection_(&connection),
      peer_(std::move(options.peer)),
      films_(options.films),
      sends_(options.sends),
      at_end_(options.at_end),
      progress_(clock),
      sender_([this] { SendPosted(); }) {}

Outbox::~Outbox() {
  // The dropped messages are destroyed once the lock is let go.
  std::deque<Message> dropped;
  {
    const std::scoped_lock lock(mutex_);
    stopping_ = Stopping::kYes;
    if (at_end_ == OutboxOptions::AtEnd::kDropsPosted) {
      sent_count_ += transport::MessageCount(posted_.size());
      dropped.swap(posted_);
    }
  }
  changed_.notify_all();
}

void Outbox::Post(Message message) {
  {
    const std::scoped_lock lock(mutex_);
    posted_.push_back(std::move(message));
    posted_count_ += transport::MessageCount(1);
  }
  changed_.notify_all();
}

void Outbox::AwaitSent() {
  const std::scoped_lock lock(mutex_);
  const transport::MessageCount posted = posted_count_;
  while (sent_count_ < posted) {
    changed_.wait(mutex_);
  }
}

bool Outbox::HasSent() const {
  const std::scoped_lock lock(mutex_);
  return sent_count_ == posted_count_;
}

std::expected<void, base::core::Error> Outbox::SendFilm(
    protocol::FilmSender film) {
  Begin(std::move(film));
  while (true) {
    const auto sent = SendNext();
    if (!sent.has_value()) {
      return std::unexpected(sent.error());
    }
    if (*sent) {
      return {};
    }
  }
}

void Outbox::Begin(protocol::FilmSender film) {
  UMBRA_ASSERT(films_ == OutboxOptions::Films::kBetweenPosts,
               "an end of a connection that sends films makes its outbox for "
               "them, and no other end has a film to send");
  film_.emplace(std::move(film));
}

std::expected<bool, base::core::Error> Outbox::SendNext() {
  AwaitSent();
  if (!film_.has_value()) {
    return true;
  }
  auto sent = film_->SendNext(*connection_);
  if (!sent.has_value() || *sent) {
    film_.reset();
  }
  return sent;
}

void Outbox::Watch() {
  const std::scoped_lock lock(mutex_);
  if (sends_ == OutboxOptions::Sends::kUnwatched) {
    return;
  }
  progress_.Look(sent_count_ < posted_count_ ? protocol::Backlog::kPending
                                             : protocol::Backlog::kEmpty,
                 connection_->figures().sent_bytes);
  if (progress_.IsLong() && closed_.empty()) {
    // The reason is kept before the close. Whoever reads the connection may
    // find it closed before the send under way fails.
    closed_ = std::format("a send to it made no progress for {} s",
                          protocol::kSilence.count());
    connection_->Close();
  }
}

std::string Outbox::WhyClosed() const {
  const std::scoped_lock lock(mutex_);
  return closed_;
}

void Outbox::SendPosted() {
  base::thread::ConfigureThread("outbox");
  while (auto next = AwaitPosted()) {
    const auto sent = (*next)(*connection_);
    if (!sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "a message to {} not sent: {}", peer_,
                      sent.error().message());
      CloseAfter(sent.error());
    }
    CountSent();
  }
}

std::optional<Outbox::Message> Outbox::AwaitPosted() {
  const std::scoped_lock lock(mutex_);
  while (posted_.empty() && stopping_ == Stopping::kNo) {
    changed_.wait(mutex_);
  }
  if (posted_.empty()) {
    return std::nullopt;
  }
  Message next = std::move(posted_.front());
  posted_.pop_front();
  return next;
}

void Outbox::CountSent() {
  {
    const std::scoped_lock lock(mutex_);
    sent_count_ += transport::MessageCount(1);
  }
  changed_.notify_all();
}

void Outbox::CloseAfter(const base::core::Error& failure) {
  if (sends_ == OutboxOptions::Sends::kUnwatched) {
    return;
  }
  {
    const std::scoped_lock lock(mutex_);
    if (closed_.empty()) {
      closed_ = std::format("a send to it failed: {}", failure.message());
    }
  }
  connection_->Close();
}

}  // namespace umbra::network::service
