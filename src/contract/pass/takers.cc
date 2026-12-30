// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the devices that take a product's zones write and read their seats.
// include/umbra/contract/pass/takers.h says what seats are.
//
// 1. A device joins. It adds one to the count, and takes the first free seat. A
//    compare-and-swap takes it, so two devices never get the same seat. A
//    device that finds no seat free takes zones without one.
// 2. After the steps that it renders, the device writes its new time per pass
//    of an image tile into its seat.
// 3. Each time it sizes a zone, the device reads the count, and every other
//    seat that shows a time. It adds up the rates of those seats. It also reads
//    whether devices are still to come.
// 4. A device leaves. It frees its seat, and takes one from the count.
//
// The count and the seats are read one after another, without a lock. So a
// device may count one device more or less than the seats it reads, for the
// zone that it sizes while another device joins or leaves.

#include "umbra/contract/pass/takers.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "umbra/contract/pass/share_by_rate.h"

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

// The time that a seat's value shows. None for a free seat, and for a seat
// whose device shows no time.
std::optional<std::chrono::duration<double>> TimeOf(double seat) {
  if (seat <= kFree) {
    return std::nullopt;
  }
  return std::chrono::duration<double>(seat);
}

}  // namespace

Taker::Taker(Takers& takers,
             std::optional<std::chrono::duration<double>> pass_time)
    : takers_(&takers) {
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
    takers_->seats_.at(*seat_).store(kFree, std::memory_order_relaxed);
  }
  takers_->count_.fetch_sub(1, std::memory_order_relaxed);
}

void Taker::Publish(std::optional<std::chrono::duration<double>> pass_time) {
  if (seat_.has_value()) {
    takers_->seats_.at(*seat_).store(SeatOf(pass_time),
                                     std::memory_order_relaxed);
  }
}

OtherTakers Taker::Others() const {
  OtherTakers others;
  // The device itself is one of the count.
  const std::uint32_t count = takers_->count_.load(std::memory_order_relaxed);
  others.count = TakerCount(count > 0 ? count - 1 : 0);
  for (std::size_t seat = 0; seat < takers_->seats_.size(); ++seat) {
    const std::optional<WorkRate> rate = RateOf(
        TimeOf(takers_->seats_.at(seat).load(std::memory_order_relaxed)));
    if (seat == seat_ || !rate.has_value()) {
      continue;
    }
    others.rated += TakerCount(1);
    others.rate_together += *rate;
  }
  return others;
}

Company Taker::company() const {
  const std::uint32_t joined = takers_->joined_.load(std::memory_order_relaxed);
  const std::uint32_t expected =
      takers_->expected_.load(std::memory_order_relaxed);
  return joined < expected ? Company::kToCome : Company::kHere;
}

}  // namespace umbra::contract::pass
