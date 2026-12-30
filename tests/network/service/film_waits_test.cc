// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how the render node counts the devices' waits that overlap a film going
// out (src/network/service/film_waits.h). Only the overlap counts, into the
// film wait. The test gives every instant itself, so it knows each overlap to
// the millisecond.

#include "film_waits.h"

#include <gtest/gtest.h>

#include <chrono>

namespace umbra::network::service {
namespace {

using std::chrono::milliseconds;

// The instant `ms` milliseconds after an arbitrary origin.
std::chrono::steady_clock::time_point At(int ms) {
  return std::chrono::steady_clock::time_point(milliseconds(ms));
}

// A device waits from 10 ms to 50 ms. A film goes out from 20 ms to 35 ms.
// 15 ms of the wait overlap the send, and count.
TEST(FilmWaitsTest, AWaitWithNoPassAtHandCountsItsOverlapWithASend) {
  FilmWaits waits;
  const FilmWaits::Mark start = waits.MarkAt(At(10));
  waits.StartSending(At(20));
  waits.EndSending(At(35));
  waits.Waited(start, At(50));
  EXPECT_EQ(waits.film_wait(), milliseconds(15));
}

// A wait that ends while the film still goes out counts up to its end, and
// the waits of two devices at once both count. A film goes out from 0 ms. One
// device waits from 5 ms to 12 ms, and another from 8 ms to 20 ms. The film is
// out at 30 ms. The waits are 7 ms and 12 ms, 19 ms together.
TEST(FilmWaitsTest, AWaitDuringASendCountsUpToItsEnd) {
  FilmWaits waits;
  waits.StartSending(At(0));
  const FilmWaits::Mark one = waits.MarkAt(At(5));
  const FilmWaits::Mark other = waits.MarkAt(At(8));
  waits.Waited(one, At(12));
  waits.Waited(other, At(20));
  waits.EndSending(At(30));
  EXPECT_EQ(waits.film_wait(), milliseconds(19));
}

// A wait with no film going out counts nothing.
TEST(FilmWaitsTest, AWaitWithNoSendCountsNothing) {
  FilmWaits waits;
  waits.StartSending(At(0));
  waits.EndSending(At(10));
  const FilmWaits::Mark start = waits.MarkAt(At(20));
  waits.Waited(start, At(40));
  EXPECT_EQ(waits.film_wait(), milliseconds(0));
}

// A new frame counts its waits from zero. A film still going out keeps
// counting for the waits of the new frame.
TEST(FilmWaitsTest, ANewFrameCountsFromZero) {
  FilmWaits waits;
  const FilmWaits::Mark start = waits.MarkAt(At(0));
  waits.StartSending(At(0));
  waits.Waited(start, At(10));
  EXPECT_EQ(waits.film_wait(), milliseconds(10));
  waits.NewFrame();
  EXPECT_EQ(waits.film_wait(), milliseconds(0));
  const FilmWaits::Mark next = waits.MarkAt(At(20));
  waits.EndSending(At(25));
  waits.Waited(next, At(30));
  EXPECT_EQ(waits.film_wait(), milliseconds(5));
}

}  // namespace
}  // namespace umbra::network::service
