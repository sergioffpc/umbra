// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lines under a phase's line that show the machine's resources, on a
// terminal (docs/adr/0074-the-progress-shows-the-machines-io.md). They show
// whether the disk, a network mount or the cluster link holds the phase
// back:
//
//   Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2 s
//     block IO ↓150.0 ↑30.0 MB/s, 35% blocked · network mounts ↓90.0 MB/s
//
// The IO line lists each resource that had traffic since the phase began,
// in a fixed order: block IO, network mounts, cluster link. Each shows:
// - its throughput over the last second, ↓ in (read, received) and ↑ out
//   (written, sent), each left out when it is zero;
// - "N% blocked": the share of the last second spent waiting on the
//   resource, capped at 100%, left out when its source is missing.
//
// The counters come from core (include/umbra/core/machine_sample.h). A
// SampleWindow keeps the phase's first sample, and the samples of the last
// second. The functions here only compute and format, so that tests give
// them samples made by hand.

#pragma once

#include <deque>
#include <string>

#include "umbra/core/machine_sample.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// The samples of a phase that its lines read: the first, taken as the
// phase began, and those of the last second.
class SampleWindow {
 public:
  // A window that starts with `first`, the phase's first sample.
  explicit SampleWindow(const core::MachineSample& first);

  // Adds `sample`, newer than every sample before. Drops the samples that
  // a sample at least a second older than `sample` makes useless.
  void Add(const core::MachineSample& sample);

  // The phase's first sample.
  [[nodiscard]] const core::MachineSample& first() const UMBRA_LIFETIMEBOUND {
    return first_;
  }
  // The oldest sample of the window: the newest one at least a second
  // before the newest sample, or the first one when none is that old.
  [[nodiscard]] const core::MachineSample& oldest() const UMBRA_LIFETIMEBOUND {
    return samples_.front();
  }
  // The newest sample.
  [[nodiscard]] const core::MachineSample& newest() const UMBRA_LIFETIMEBOUND {
    return samples_.back();
  }

 private:
  // The phase's first sample.
  core::MachineSample first_;
  // The samples of the window, oldest first. It is never empty.
  std::deque<core::MachineSample> samples_;
};

// The IO line of `window`: its resources, separated by " · ". It is empty
// when no resource had traffic, or while the window holds one sample.
[[nodiscard]] std::string IoLine(const SampleWindow& window);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
