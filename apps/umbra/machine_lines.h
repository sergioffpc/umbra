// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lines under a phase's line that show the machine's resources, on a
// terminal (docs/adr/0074-the-progress-shows-the-machines-io.md). They show
// whether the CPU, the memory, the GPUs, the disk or the network holds the
// phase back:
//
//   Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.00 s
//     cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
//     gpu 88% busy, 9% throttled, 15% others · vram 80%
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
// The GPU line shows the machine's GPU devices, as their render node reads
// them through NVML (include/umbra/base/machine/live_devices.h), over the last
// second:
// - "N% busy": the share of the time a kernel ran;
// - "N% throttled": the share of the time the GPU ran slowed by its power
//   or thermal limit;
// - "N% others": the share of the GPU's time that other processes took;
// - "vram N%": the VRAM in use over the VRAM there is.
// The shares are means over the GPUs that hold them, as "cpu N%" is over
// the CPUs. The VRAM sums the GPUs' memory in use and their totals. The
// machine's GPU devices are those on the board of the sample's host: a
// render node's own, or those of the render node that `umbra render`
// forks. A GPU in trouble shows in its device line.
//
// The IO line lists each resource that had traffic since the phase began,
// in a fixed order: the disk, then the network. The network sums the
// network mounts and umbra's connections. Each resource shows:
// - its throughput over the last second, ↓ in (read, received) and ↑ out
//   (written, sent), each left out when it is zero;
// - "N% blocked": the share of the last second spent waiting on the
//   resource, capped at 100%, left out when its source is missing. The
//   network's is the larger share of its two sources, which may overlap.
// The kernel's counters miss a wait on a FUSE mount, virtiofs included. So
// each resource has a sampled share too: the time the wait sampler caught
// a thread of umbra's process waiting on such a mount
// (include/umbra/base/machine/wait_sampler.h). A process's sampler sees its
// own threads alone. So the render nodes of the same host count too: the
// one `umbra render` forks, and any `umbra join` of the machine. Their
// heartbeats carry what their samplers caught
// (include/umbra/base/machine/live_waits.h). A render node's share is the
// growth of its sampled time between its last two heartbeats, over the time
// between them. "N% blocked" is the largest of the share above, the
// process's sampled share, and each such render node's share. Shares that
// may overlap are never added. No counter holds the bytes of such a mount,
// so a resource with a sampled wait since the phase began, the process's
// or such a render node's, is listed too. A render node of another host
// waits on another machine, and changes nothing here.
//
// The figures of waiting are marked in reverse video while they hold the
// phase back (apps/umbra/figure_marks.h). They are "throttled",
// "pressure", "stalled", the GPUs' "throttled" and "others", and "blocked"
// here, and on the device lines each "waiting" and "throttled: <reason>".
//
// The counters come from machine (include/umbra/base/machine/machine_sample.h).
// A SampleWindow keeps the phase's first sample, and the samples of the last
// second. The functions here only compute and format, so that tests give
// them samples made by hand.

#pragma once

#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

#include "figure_marks.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/machine_sample.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// The samples of a phase that its lines read: the first, taken as the
// phase began, and those of the last second.
class SampleWindow {
 public:
  // A window that starts with `first`, the phase's first sample.
  explicit SampleWindow(const base::machine::MachineSample& first);

  // Adds `sample`, newer than every sample before. Drops the samples that
  // a sample at least a second older than `sample` makes useless.
  void Add(const base::machine::MachineSample& sample);

  // The phase's first sample.
  [[nodiscard]] const base::machine::MachineSample& first() const
      UMBRA_LIFETIMEBOUND {
    return first_;
  }
  // The oldest sample of the window: the newest one at least a second
  // before the newest sample, or the first one when none is that old.
  [[nodiscard]] const base::machine::MachineSample& oldest() const
      UMBRA_LIFETIMEBOUND {
    return samples_.front();
  }
  // The newest sample.
  [[nodiscard]] const base::machine::MachineSample& newest() const
      UMBRA_LIFETIMEBOUND {
    return samples_.back();
  }

 private:
  // The phase's first sample.
  base::machine::MachineSample first_;
  // The samples of the window, oldest first. It is never empty.
  std::deque<base::machine::MachineSample> samples_;
};

// The CPU and memory line of `window`: the CPU's shares and the memory's,
// separated by " · ". It is empty without a figure. `marks` marks its
// figures of waiting.
[[nodiscard]] std::string CpuMemoryLine(const SampleWindow& window,
                                        FigureMarks& marks);

// The GPU line of `window`: the shares of the machine's GPU devices, then
// their VRAM, separated by " · ", in the newest sample. It is empty
// without a GPU device on the machine, or without a figure. `marks` marks
// its shares throttled and taken by others; the share busy and the VRAM
// are never marked.
[[nodiscard]] std::string GpuLine(const SampleWindow& window,
                                  FigureMarks& marks);

// The IO line of `window`: its resources, separated by " · ". It is empty
// when no resource had traffic or a sampled wait, or while the window holds
// one sample. `marks` marks each resource's share blocked.
[[nodiscard]] std::string IoLine(const SampleWindow& window,
                                 FigureMarks& marks);

// The most device lines drawn. Past it, the devices that waited most fill
// all but the last line, which counts the rest.
inline constexpr std::size_t kMostDeviceLines = 8;

// The lines of the render devices on the board, one each, in the window's
// newest sample:
//
//   render-01 cpu1   3% waiting, ram 62%, throttled: thermal
//   render-02 gpu0  48% waiting, vram 29%
//
// The render nodes go by name in natural order, then by number. Two render
// nodes of one name take their numbers after it: "render-01#3". Within a
// render node, the CPU devices go first, then the GPU devices, each by
// index. Each line shows:
// - "N% waiting": the share of the time between the device's last two
//   heartbeats that it waited for passes. A device heard once has none
//   yet;
// - "ram N%" or "vram N%": its memory in use, over its total;
// - "throttled: thermal" or "throttled: power", only when its clocks are
//   slowed down.
// Past kMostDeviceLines devices, the 7 that waited most show, in the same
// order, then "… K more devices, at most P% waiting". `marks` marks each
// share waited, and the slowdown whenever it shows.
[[nodiscard]] std::vector<std::string> DeviceLines(const SampleWindow& window,
                                                   FigureMarks& marks);

// Whether `first` goes before `second` in natural order: digits compare as
// numbers, by value, and the rest by character. "render-2" goes before
// "render-10".
[[nodiscard]] bool IsNaturallyBefore(std::string_view first,
                                     std::string_view second);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
