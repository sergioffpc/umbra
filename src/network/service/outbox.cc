// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the small messages and the films of a render node take turns on its
// connection. src/network/service/outbox.h says why they do.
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
// 4. As the outbox is destroyed, its thread sends what is left in the queue,
//    then stops.

#include "outbox.h"

#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/network/protocol/film_sender.h"

namespace umbra::network::service {

Outbox::~Outbox() {
  {
    const std::scoped_lock lock(mutex_);
    stopping_ = Stopping::kYes;
  }
  changed_.notify_all();
}

void Outbox::Post(Message message) {
  {
    const std::scoped_lock lock(mutex_);
    posted_.push_back(std::move(message));
    ++posted_count_;
  }
  changed_.notify_all();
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
  film_.emplace(std::move(film));
}

std::expected<bool, base::core::Error> Outbox::SendNext() {
  AwaitSent();
  auto sent = film_.has_value() ? film_->SendNext(*connection_)
                                : std::expected<bool, base::core::Error>(true);
  if (!sent.has_value() || *sent) {
    film_.reset();
  }
  return sent;
}

void Outbox::SendPosted() {
  base::thread::ConfigureThread("outbox");
  while (auto next = AwaitPosted()) {
    if (auto sent = (*next)(*connection_); !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "a message posted not sent: {}",
                      sent.error().message());
    }
    {
      const std::scoped_lock lock(mutex_);
      ++sent_count_;
    }
    changed_.notify_all();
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

void Outbox::AwaitSent() {
  const std::scoped_lock lock(mutex_);
  const std::uint64_t posted = posted_count_;
  while (sent_count_ < posted) {
    changed_.wait(mutex_);
  }
}

}  // namespace umbra::network::service
