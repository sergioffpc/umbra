// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a device sees of the other devices that take a product's passes:
// each one's time per pass, as it timed itself. A device sizes its batch
// from them (include/umbra/contract/pass/batch_size.h). The devices show
// each other their times through the product's Takers
// (include/umbra/contract/pass/takers.h).
//
// Two figures come of the times. The rate of the others, summed, weighs a
// device's share of the passes left. And the time the others take for k
// passes tells whether a device's batch ends after theirs. That time counts
// whole passes: a device renders its passes one after another, and two
// devices never split one pass. So k passes among n devices take at least
// the time of one pass, however many devices there are. A rate summed over
// the devices would see them done sooner.
//
// Other device j may be rendering a batch, which ends in e_j from now. It then
// renders its passes one after another, each at its own time per pass t_j.
// By a time T, it has finished ⌈(T − e_j)/t_j⌉ − 1 passes, those that end
// strictly before T. The others finish k passes before T when these add up
// to k or more, and every batch they render has ended. A batch that ends
// past T keeps the product open past T anyway.

#pragma once

#include <array>
#include <chrono>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The most devices whose times the takers of one product hold. A machine
// has a few CPU NUMA nodes and GPUs. A device past them takes passes, and
// counts among the devices that take, but the others do not see its time.
// 63 seats end the takers, and the PassCounter that holds them, on a cache
// line's end.
inline constexpr base::quantity::DeviceCount kMostTimedTakers{63};

// Whether every device a product expects has joined it. Until then, the
// devices a device sees are not all those that will take.
enum class Company : std::uint8_t {
  // Every device the product expects has joined.
  kHere,
  // Devices the product expects are still to come.
  kToCome,
};

// The other devices that take passes of the product now, as they timed
// themselves. Devices that have no time yet count in none of the figures.
class OtherDevices {
 public:
  // No other device with a time, and every device the product expects here.
  OtherDevices() = default;

  // No other device with a time yet, and `company`.
  explicit OtherDevices(Company company) : company_(company) {}

  // Counts another device of `pass_time` a pass, which ends the batch it
  // renders in `busy`, zero when it renders none. A time of zero or less
  // shows none, and the devices past kMostTimedTakers are not counted.
  void Add(std::chrono::duration<double> pass_time,
           std::chrono::duration<double> busy = {});

  // The other devices that show a time.
  [[nodiscard]] base::quantity::DeviceCount timed() const { return timed_; }

  // Whether devices the product expects are still to come.
  [[nodiscard]] Company company() const { return company_; }

  // The time per pass of the fastest other device. Zero when no other
  // device shows a time.
  [[nodiscard]] std::chrono::duration<double> Fastest() const;

  // 1/R: the time the other devices take for one pass between them, at the
  // summed rate R of their passes. Zero when no other device shows a time.
  [[nodiscard]] std::chrono::duration<double> PassTimeTogether() const;

  // Whether the other devices end the batches they render, then finish
  // `passes` passes, strictly before `time` from now. A pass or a batch
  // that ends with `time`, to a thousandth of a pass, ends in time. No other
  // device with a time finishes none.
  [[nodiscard]] bool CanFinishBefore(base::quantity::PassCount passes,
                                     std::chrono::duration<double> time) const;

 private:
  // The time per pass of each other device that shows one, the first
  // timed_ of them, and the time until it ends the batch it renders.
  std::array<std::chrono::duration<double>, kMostTimedTakers.Value()>
      pass_times_{};
  std::array<std::chrono::duration<double>, kMostTimedTakers.Value()> busy_{};
  base::quantity::DeviceCount timed_;
  Company company_ = Company::kHere;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
