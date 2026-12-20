// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices that take a product's passes show each other their
// times. See include/umbra/contract/pass/takers.h.
//
// 1. A Taker joins: it adds one to the count, and holds the first free
//    seat, by a compare-and-swap from free.
// 2. As it renders a batch, the device stores when the batch should end,
//    from its time per pass. After the batch, it stores its new time per
//    pass in its seat, and that it renders none.
// 3. Before each batch, the device reads every other seat that shows a
//    time, and how long its device still renders (OtherDevices).
//    A device also sees whether devices it expects are still to come.
// 4. A step aside takes one from the count only while the count is above
//    one, in a compare-and-swap loop. The seat then shows no time.
// 5. The Taker leaves: it frees its seat, and takes one from the count
//    unless it stepped aside.
// 6. A step aside and a leave wake the devices that wait on the feed, after
//    the count and the seat change. So a device woken sees the change.

#include "umbra/contract/pass/takers.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/other_devices.h"
#include "umbra/contract/pass/pass_feed.h"

namespace umbra::contract::pass {

namespace {

// What a seat holds when no device holds it.
constexpr double kFree = 0.0;
// What a held seat holds when its device shows no time.
constexpr double kUntimed = -1.0;

// The seat's value for `pass_time`: its seconds, or kUntimed for none or
// for a time too short to tell from a free seat.
double SeatOf(std::optional<std::chrono::duration<double>> pass_time) {
  if (!pass_time.has_value() ||
      *pass_time <= std::chrono::duration<double>::zero()) {
    return kUntimed;
  }
  return pass_time->count();
}

}  // namespace

Taker::Taker(Takers& takers,
             std::optional<std::chrono::duration<double>> pass_time,
             PassFeed* UMBRA_NULLABLE feed)
    : takers_(&takers), feed_(feed) {
  takers.count_.fetch_add(1, std::memory_order_relaxed);
  takers.joined_.fetch_add(1, std::memory_order_relaxed);
  for (std::size_t seat = 0; seat < takers.seats_.size(); ++seat) {
    double free = kFree;
    if (takers.seats_.at(seat).compare_exchange_strong(
            free, SeatOf(pass_time), std::memory_order_relaxed)) {
      seat_ = seat;
      return;
    }
  }
}

Taker::~Taker() {
  if (seat_.has_value()) {
    takers_->ends_.at(*seat_).store(0, std::memory_order_relaxed);
    takers_->seats_.at(*seat_).store(kFree, std::memory_order_relaxed);
  }
  if (state_ == State::kTaking) {
    takers_->count_.fetch_sub(1, std::memory_order_relaxed);
  }
  Wake();
}

void Taker::Wake() const {
  if (feed_ != nullptr) {
    feed_->OnTakersChanged();
  }
}

void Taker::Show(std::optional<std::chrono::duration<double>> pass_time) {
  if (seat_.has_value()) {
    takers_->ends_.at(*seat_).store(0, std::memory_order_relaxed);
    takers_->seats_.at(*seat_).store(SeatOf(pass_time),
                                     std::memory_order_relaxed);
  }
}

void Taker::Renders(std::chrono::steady_clock::time_point start,
                    base::quantity::PassCount passes,
                    std::optional<std::chrono::duration<double>> pass_time) {
  if (!seat_.has_value() || !pass_time.has_value()) {
    return;
  }
  const auto end =
      start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                  *pass_time * static_cast<double>(passes.Value()));
  takers_->ends_.at(*seat_).store(end.time_since_epoch().count(),
                                  std::memory_order_relaxed);
}

void Taker::Publish(std::optional<std::chrono::duration<double>> pass_time) {
  if (state_ == State::kTaking) {
    Show(pass_time);
  }
}

OtherDevices Taker::Others() const {
  OtherDevices others(Coming());
  const auto now = std::chrono::steady_clock::now();
  for (std::size_t seat = 0; seat < takers_->seats_.size(); ++seat) {
    const double time =
        takers_->seats_.at(seat).load(std::memory_order_relaxed);
    if (seat == seat_ || time <= kFree) {
      continue;
    }
    const std::int64_t end =
        takers_->ends_.at(seat).load(std::memory_order_relaxed);
    const std::chrono::duration<double> busy =
        end == 0 ? std::chrono::duration<double>{}
                 : std::chrono::steady_clock::time_point(
                       std::chrono::steady_clock::duration(end)) -
                       now;
    others.Add(std::chrono::duration<double>(time), busy);
  }
  return others;
}

Company Taker::Coming() const {
  const std::uint32_t joined = takers_->joined_.load(std::memory_order_relaxed);
  const std::uint32_t expected =
      takers_->expected_.load(std::memory_order_relaxed);
  return joined < expected ? Company::kToCome : Company::kHere;
}

Aside Taker::StepAside() {
  std::uint32_t count = takers_->count_.load(std::memory_order_relaxed);
  while (count > 1) {
    // On failure, the exchange reloads `count`, and the loop looks again.
    if (takers_->count_.compare_exchange_weak(count, count - 1,
                                              std::memory_order_relaxed)) {
      state_ = State::kAside;
      Show(std::nullopt);
      Wake();
      return Aside::kSteppedAside;
    }
  }
  return Aside::kLast;
}

void Taker::StepBack(std::optional<std::chrono::duration<double>> pass_time) {
  if (state_ == State::kAside) {
    takers_->count_.fetch_add(1, std::memory_order_relaxed);
    state_ = State::kTaking;
  }
  Show(pass_time);
}

}  // namespace umbra::contract::pass
