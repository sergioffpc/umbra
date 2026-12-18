// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lines under a phase's line that show the machine's resources, on a
// terminal (docs/adr/0074-the-progress-shows-the-machines-io.md). They show
// whether the CPU, the memory, the disk or the network holds the phase
// back:
//
//   Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
//     cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
//     disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s, 60% blocked
//
// The CPU and memory line shows umbra's cgroup, over the last second:
// - "N% busy": the CPU time the cgroup ran, over the CPUs umbra may use. A
//   CPU device keeps them near 100% by design, so busy alone is no
//   bottleneck;
// - "N% throttled": the time the cgroup's CPU quota held it;
// - "N% pressure": the time a thread was ready to run and had no CPU;
// - "ram N%": the memory only swap or the OOM killer frees, over the
//   cgroup's limit, or over the machine's memory without one. It is the
//   only figure of now, not of the last second;
// - "N% stalled": the time a task waited for memory.
// A figure without its source is left out, and a resource without any.
//
// The IO line lists each resource that had traffic since the phase began,
// in a fixed order: the disk, then the network. The network sums the
// network mounts and umbra's connections. Each resource shows:
// - its throughput over the last second, ↓ in (read, received) and ↑ out
//   (written, sent), each left out when it is zero;
// - "N% blocked": the share of the last second spent waiting on the
//   resource, capped at 100%, left out when its source is missing. The
//   network's is the larger share of its two sources, which may overlap.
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

// The CPU and memory line of `window`: the CPU's shares and the memory's,
// separated by " · ". It is empty without a figure.
[[nodiscard]] std::string CpuMemoryLine(const SampleWindow& window);

// The IO line of `window`: its resources, separated by " · ". It is empty
// when no resource had traffic, or while the window holds one sample.
[[nodiscard]] std::string IoLine(const SampleWindow& window);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
