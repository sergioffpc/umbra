// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lines under the progress of a phase, which show what the machine is doing
// (docs/adr/0074-the-progress-shows-the-machines-io.md). This file owns what
// each figure of these lines means.
//
// The problem. A render runs, and is slower than it could be. The image comes
// out right all the same, so nothing tells the user. The cause may be a disk
// that cannot keep up, a container with too few CPUs, or another program on the
// GPU. The user could change it, if they knew.
//
// The solution. On a terminal, under the line of the phase, umbra shows how
// much each resource of the machine is used, and how long umbra waited for it:
//
//   Rendering cornell_box.exr:  42% (108/256 spp) | 63.5 spp/s, ETA 2.33 s
//     cpu 94% busy, 12% throttled, 5% pressure · ram 68%, 3% stalled
//     gpu 88% busy, 9% throttled, 15% others · vram 80%
//     disk ↓150.0 ↑30.0 MB/s, 18% blocked · network ↓1.2 GB/s, 60% blocked
//     render-01 gpu1   3% waiting, vram 62%, throttled: thermal
//
// The figures of waiting are the ones that matter. A CPU that is 94% busy does
// its work. A network on which umbra is blocked 60% of the time holds the
// render back. So a high figure of waiting is drawn in reverse video
// (apps/umbra/figure_marks.h).
//
// The last second. A percentage is a share of the last second, unless said
// otherwise below. It comes from counters that only grow
// (include/umbra/base/machine/machine_sample.h). The progress reads them every
// 100 ms. A SampleWindow keeps what was read in the last second, and the growth
// of a counter from its oldest sample to its newest gives the figure.
//
// A figure that the machine cannot measure is left out. A resource without any
// figure is left out, and so is a line without any.
//
// The CPU and memory line. Its figures are those of umbra's cgroup, the group
// of processes that Linux limits together, such as a container:
//
//   figure          what it is a share of
//   N% busy         the time of the CPUs that umbra may use: they ran umbra
//   N% throttled    the periods of the quota: the CPU limit stopped umbra
//   N% pressure     the time: a thread was ready to run, and had no CPU
//   ram N%          the memory limit, or the machine's memory without one:
//                   what umbra holds, and the kernel cannot drop
//   N% stalled      the time: a thread waited for memory
//
// A CPU device keeps its CPUs near 100% busy by design, so that figure alone is
// no problem. `ram` is as of the newest sample, and not over the last second.
//
// The GPU line. It covers the GPUs of this machine that render. Their render
// node reads the figures through NVML, the library of NVIDIA's driver for such
// figures, and sends them with its heartbeats
// (include/umbra/base/machine/live_devices.h):
//
//   figure          what it is a share of
//   N% busy         the time: the GPU was computing
//   N% throttled    the time: its power or heat limit slowed it down
//   N% others       the time: other programs had the GPU
//   vram N%         the GPUs' own memory: what is in use
//
// With several GPUs, the first three are the mean over the GPUs that have the
// figure. `vram` is the memory in use of all of them, over the memory of all.
//
// The IO line. It has the disk, then the network, each shown once it has been
// used since the phase began. The network is two things together: the file
// servers that the machine reads and writes, and the connections between
// umbra's own processes. Each resource shows:
//
// - its rates, in bytes per second: ↓ what came in, by a read or a message
//   received, and ↑ what went out. A rate of zero is left out, and with both
//   zero the line shows "0.0 B/s";
// - "N% blocked", the share of the time that umbra waited for it, 100% at most.
//
// One wait, several sources. Up to four sources may tell how long umbra waited
// on a resource:
//
// - the kernel's counters. They miss waits on some file systems, those that a
//   program outside the kernel serves;
// - the wait sampler, which finds those by looking at umbra's threads
//   (include/umbra/base/machine/wait_sampler.h). It sees only its own process;
// - for the network, the time that messages to other umbra processes waited to
//   leave;
// - the wait samplers of the render nodes on this machine
//   (apps/umbra/node_shares.h).
//
// Two sources may see the same wait, or two waits at the same time. If they
// were added, 60% and 50% would give 110% of a second. So the line shows the
// largest, and never the sum.
//
// A file system that the kernel's counters miss has no count of its bytes
// either. So a resource that a sampler caught a wait on shows even when no byte
// was counted. A render node of another machine changes nothing here, because
// it waits on the disk of that machine.
//
// The device lines. A render phase has one more line for each device that
// renders, of every machine. DeviceLines says what they show.
//
// These functions only compute and write text. The caller gives them the
// samples (apps/umbra/progress_output.cc), so a test can give them samples of
// its own.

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

  // Adds `sample`, newer than every sample before. Of the samples that are a
  // second older than `sample` or more, only the newest stays, since the growth
  // over the last second starts from it.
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

// The CPU and memory line of `window`. " · " separates the CPU's figures from
// the memory's. It is empty without a figure. `marks` marks its figures of
// waiting.
[[nodiscard]] std::string CpuMemoryLine(const SampleWindow& window,
                                        FigureMarks& marks);

// The GPU line of `window`, from its newest sample. " · " separates the shares
// of the machine's GPU devices from their VRAM. It is empty without a GPU
// device on the machine, or without a figure. `marks` marks the shares
// throttled and taken by others, and never the share busy or the VRAM.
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
//   render-01 gpu1   3% waiting, vram 62%, throttled: thermal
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
// With more than kMostDeviceLines devices, the 7 that waited most show, in the
// same order. A last line counts the others, with the largest share that one of
// them waited: "… 3 more devices, at most 3% waiting". `marks` marks each share
// waited when it is high, and the slowdown whenever it shows.
[[nodiscard]] std::vector<std::string> DeviceLines(const SampleWindow& window,
                                                   FigureMarks& marks);

// Whether `first` goes before `second` in natural order, the order that a
// person expects of names with numbers in them. The digits in a row compare as
// one number, by its value, and the rest by character. So "render-2" goes
// before "render-10", though the character '1' comes before '2'.
[[nodiscard]] bool IsNaturallyBefore(std::string_view first,
                                     std::string_view second);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
