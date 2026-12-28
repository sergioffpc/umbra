// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What one device knows of the other devices that render the same product: how
// long each takes per sample pass, and how long it is still busy. This file
// owns how a device tells when the others will be done.
//
// The problem. Near the end of a product, a device must not start a batch that
// ends after everyone else has finished
// (include/umbra/contract/pass/batch_size.h). So it needs two answers about the
// others: how fast they are together, and by when they can render a given
// number of passes.
//
// The speed together. A device of 1 ms per pass renders 1 pass per millisecond,
// and one of 2 ms renders half a pass. Together they render 1.5, which is one
// pass every 0.67 ms. The share of the passes left uses this number.
//
// Whole passes. The speed together does not say when a few passes are done. Two
// devices never split one pass. Take two GPUs of 1 ms per pass, and 3 passes.
// At 2 passes per millisecond, 3 passes would take 1.5 ms. But the third pass
// starts only once a GPU is free, and ends at 2 ms:
//
//   ms     0       1       2
//   gpu0   │ pass  │ pass  │
//   gpu1   │ pass  │
//
// So the file counts whole passes, device by device. For a time T from now:
//
// 1. Device j first ends the batch that it renders, which takes it e more
//    milliseconds, or 0 when it renders none.
// 2. It then renders passes one after another, of t milliseconds each. They end
//    at e + t, e + 2t, e + 3t, and so on.
// 3. The passes that end before T count as finished. Before T = 1.9 ms, each
//    GPU above finishes one.
// 4. The passes of all the devices are added up: 2 above. So the GPUs do not
//    finish 3 passes before 1.9 ms.
//
// A device whose batch ends at T or after it keeps the product open until then.
// The others are then not finished before T, however many passes they render.
// The passes that device j finishes before T are
//
//   ⌈(T − e) / t⌉ − 1
//
// The devices show each other their times through the product's Takers
// (include/umbra/contract/pass/takers.h).

#pragma once

#include <array>
#include <chrono>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// The most devices of one product whose times are kept. A machine has a few CPU
// NUMA nodes and GPUs, so 63 are plenty. A device past them renders like any
// other, and counts among the devices that take. Only its time stays unseen.
// With 63 seats, the Takers, and the PassCounter that holds them, end at the
// end of a cache line.
inline constexpr base::quantity::DeviceCount kMostTimedTakers{63};

// Whether every device that a product expects has joined it. Until then, a
// device does not see all those that will take passes.
enum class Company : std::uint8_t {
  // Every device the product expects has joined.
  kHere,
  // Devices the product expects are still to come.
  kToCome,
};

// The other devices that take passes of the product now, as they timed
// themselves. A device that has no time yet counts in none of the figures.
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

  // The time that the other devices take per pass together: 1 divided by the
  // passes that they render per second, added up. Zero when no other device
  // shows a time.
  [[nodiscard]] std::chrono::duration<double> PassTimeTogether() const;

  // Whether the other devices end the batches they render, then finish `passes`
  // passes, strictly before `time` from now. An end within a thousandth of a
  // pass of `time` counts as at `time`, not before it. When no other device
  // shows a time, they finish none.
  [[nodiscard]] bool CanFinishBefore(base::quantity::PassCount passes,
                                     std::chrono::duration<double> time) const;
  // Does what CanFinishBefore does for the `work` of devices that render
  // zones, whose times are per pass of an image tile
  // (include/umbra/contract/pass/zone_size.h).
  [[nodiscard]] bool CanFinishBefore(base::quantity::ImageTilePassTotal work,
                                     std::chrono::duration<double> time) const;

 private:
  // CanFinishBefore for `work` units of work, each a pass, or a pass of an
  // image tile: the devices' times are per unit, so both count alike.
  [[nodiscard]] bool CanFinish(base::quantity::ImageTilePassTotal work,
                               std::chrono::duration<double> time) const;

  // The other devices that show a time, in the first timed_ places of both
  // arrays: each one's time per pass, and the time until it ends the batch it
  // renders.
  std::array<std::chrono::duration<double>, kMostTimedTakers.Value()>
      pass_times_{};
  std::array<std::chrono::duration<double>, kMostTimedTakers.Value()> busy_{};
  base::quantity::DeviceCount timed_;
  Company company_ = Company::kHere;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
