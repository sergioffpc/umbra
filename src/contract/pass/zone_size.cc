// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device sizes its zones. include/umbra/contract/pass/zone_size.h says
// what the rule is for, and how a device averages its time.

#include "umbra/contract/pass/zone_size.h"

#include <chrono>
#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/share_by_rate.h"
#include "umbra/contract/pass/takers.h"

namespace umbra::contract::pass {

ZoneLimit ZoneSize::Next(const SharedWork& shared) const {
  const std::optional<std::chrono::duration<double>> time = ImageTilePassTime();
  // A device that starts a product before the others have joined cannot tell
  // how fast they will render the rest: it takes its first zone.
  if (!time.has_value() ||
      (product_ == Product::kStarting && shared.company == Company::kToCome)) {
    return {.image_tiles = first_, .work = kAllWork};
  }
  return {
      .image_tiles = kAllImageTiles,
      .work = ShareByRate(shared.left, RateOf(time), shared.others),
  };
}

void ZoneSize::Rendered(base::quantity::SampleTotal samples,
                        std::chrono::duration<double> time) {
  if (samples == base::quantity::SampleTotal()) {
    return;
  }
  const std::chrono::duration<double> newest =
      time / static_cast<double>(samples.Value());
  product_ = Product::kStarted;
  if (!sample_time_.has_value()) {
    sample_time_ = newest;
    return;
  }
  *sample_time_ += kSampleTimeWeight * (newest - *sample_time_);
}

}  // namespace umbra::contract::pass
