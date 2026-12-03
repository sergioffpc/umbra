// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's sends interleave on its connection. What they are,
// and why small messages go out between a film's chunks, is in
// src/remote/outbox.h.
//
// 1. A post while no film goes out is sent on the caller's thread, as it
//    would be without an outbox: the connection serializes whole messages.
// 2. Once a film begins, posts are queued under the lock, and the film's
//    thread sends them, outside the lock, before each of the film's
//    messages.
// 3. When the film's last message is out, the film's thread empties the
//    queue and marks the film done in one step under the lock, so that a
//    post never lands in a queue nobody empties.

#include "outbox.h"

#include <expected>
#include <mutex>
#include <optional>
#include <utility>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/remote/protocol.h"

namespace umbra::remote {

std::expected<void, core::Error> Outbox::Post(Message message) {
  {
    const std::scoped_lock lock(mutex_);
    if (film_state_ == Film::kGoing) {
      posted_.push_back(std::move(message));
      return {};
    }
  }
  return message(*connection_);
}

std::expected<void, core::Error> Outbox::SendFilm(FilmSender film) {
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

void Outbox::Begin(FilmSender film) {
  film_.emplace(std::move(film));
  const std::scoped_lock lock(mutex_);
  film_state_ = Film::kGoing;
}

std::expected<bool, core::Error> Outbox::SendNext() {
  SendPosted(Film::kGoing);
  auto sent = film_.has_value() ? film_->SendNext(*connection_)
                                : std::expected<bool, core::Error>(true);
  const bool done = !sent.has_value() || *sent;
  if (done) {
    film_.reset();
    SendPosted(Film::kNone);
  }
  return sent;
}

void Outbox::SendPosted(Film then) {
  while (auto next = TakePosted(then)) {
    if (auto sent = (*next)(*connection_); !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "a message posted not sent: {}",
                      sent.error().message());
    }
  }
}

std::optional<Outbox::Message> Outbox::TakePosted(Film then) {
  const std::scoped_lock lock(mutex_);
  if (posted_.empty()) {
    film_state_ = then;
    return std::nullopt;
  }
  Message next = std::move(posted_.front());
  posted_.pop_front();
  return next;
}

}  // namespace umbra::remote
