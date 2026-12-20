// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node counts its devices' waits against its films' sends.
// src/network/service/film_waits.h says what the two sums are. The films'
// clock is the time films had spent going out. A wait's share of the sends is
// that clock at its end, less that clock at its start.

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
