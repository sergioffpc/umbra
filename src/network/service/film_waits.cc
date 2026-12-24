// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the films' clock is read, and how a wait adds to its sum.
// src/network/service/film_waits.h says what they are.
//
// The clock at an instant is the time of all the films that are out, plus, if
// one is going out, the time since it started.

#include "film_waits.h"

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

void FilmWaits::StartSending(TimePoint now) { sending_since_ = now; }

void FilmWaits::EndSending(TimePoint now) {
  if (sending_since_.has_value()) {
    sent_time_ += now - *sending_since_;
    sending_since_.reset();
  }
}

FilmWaits::Mark FilmWaits::MarkAt(TimePoint when) const {
  UMBRA_ASSERT(!sending_since_.has_value() || when >= *sending_since_,
               "a mark is never earlier than the send going out");
  return {
      .sending =
          sent_time_ +
          (sending_since_.has_value() ? when - *sending_since_ : Duration{}),
  };
}

void FilmWaits::Waited(const Mark& start, TimePoint now, WaitKind kind) {
  const Duration overlap = MarkAt(now).sending - start.sending;
  switch (kind) {
    case WaitKind::kForPasses:
      film_wait_ += overlap;
      return;
    case WaitKind::kAside:
      aside_wait_ += overlap;
      return;
  }
}

void FilmWaits::NewFrame() {
  film_wait_ = {};
  aside_wait_ = {};
}

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
