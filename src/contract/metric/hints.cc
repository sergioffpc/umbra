// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each rule reads its figures and words its hint. The rules, and why
// each needs two figures that agree, are in
// include/umbra/contract/metric/hints.h.
//
// 1. memory-limit. The cgroup reached its memory limit (memory.events),
//    and umbra's threads read pages back from the disk (major faults). At
//    the limit the kernel reclaims the cgroup's pages, page cache included.
//    So the limit was below what the frame needed: the peak RSS and the
//    files it read, together. The remedy raises the limit to 1.5 times the
//    larger of the limit and the peak RSS, rounded up to whole GiB.
// 2. memory-stall. A task of the cgroup waited for memory
//    (memory.pressure) for a share of the frame. umbra's threads read
//    pages back from the disk (major faults). The cgroup never reached its
//    limit. So the machine, not the container, ran short of memory.
// 3. cpu-limit. The cgroup's quota (cpu.max) is below the CPUs umbra may
//    run on. The cgroup's throttled time (cpu.stat) is a share of the
//    frame's time. The remedy is a quota of every CPU umbra runs on.
// 4. cpu-pressure. A thread of the cgroup was ready and had no CPU
//    (cpu.pressure) for a share of the frame. Meanwhile the cgroup ran on
//    fewer CPUs than it may use (cpu.stat's usage). Those are the lesser
//    of the quota and the affinity. So other processes held the rest.
// 5. load-io, write-io and checkpoint-io. The phase was blocked on IO for
//    a share of its time: the larger of the cgroup's stall (io.pressure)
//    and the sampled wait of the resource the file is on
//    (base::machine::BlockedOn). Meanwhile umbra itself read, wrote or
//    faulted pages in (getrusage), or the phase's file is on a network
//    mount or an other mount (base::machine::FileSystemOf). No counter
//    holds the bytes of an other mount, so its blocked share alone fires
//    the hint.
// 6. device-throttled. Each heartbeat of a render node says whether each
//    device was slowed down. The coordinator node counts the time between
//    heartbeats that said so, by reason. The hint names the reason of the
//    longer time.
// 7. network-buffer. A render node's devices waited for passes, while a
//    film of theirs was still being sent, for a share of their render time.
//    A kernel caps the connection's buffer below the size umbra wants.
//    a. The coordinator node receives one film at a time per product frame. A
//       product ends only once every pass of it is folded. So a film that
//       crawls holds the devices up.
//    b. A sender may have at most a receive window of bytes
//       unacknowledged. So a buffer below the link's bandwidth-delay
//       product caps the rate at buffer / round trip
//       (include/umbra/network/transport/tcp_transport.h).
// 8. retransmissions. The share of the TCP segments sent to a render node
//    over the frame that were sent again.
// 9. too-few-passes. With P passes and D devices that fit, D − P devices
//    get no pass. Each pass waits on one device alone. So fewer devices, on
//    fewer render nodes, render the frame as fast. The remedy counts the
//    render nodes that suffice, those of the most devices first.
// 10. film-interval. N render nodes, each costing the coordinator node C per
//    film interval T, take N·C/T of the coordinator node's time. Keeping that
//    within the budget f needs T = N·C/f, which was beyond the longest, L.
//    The finding says where most of a film's time went: to receiving it,
//    or to folding it, whichever is more than half. The remedy depends on
//    the run:
//    a. Several frames render sooner as a render farm. Each machine, or
//       smaller cluster, renders frames of its own.
//    b. One frame renders sooner on fewer render nodes. At most ⌊N·L/T⌋
//       of them, and at least 1, keep N·C/L within f.

#include "umbra/contract/metric/hints.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/io_wait.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/machine/thread_wait.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/frame_statistics.h"

namespace umbra::contract::metric {
namespace {

using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::Fraction;

// The shortest phase that a hint is given for. A shorter phase is not worth
// a change of the system.
constexpr PhaseTime kShortestPhase{1.0};

// The major page faults in a frame from which a reached memory limit is a
// hint. A cold page cache faults a few hundred.
constexpr std::uint64_t kMajorFaults = 1000;

// The share of the frame from which a CPU limit's throttling is a hint.
constexpr Fraction kThrottledShare(0.1F);

// The share of the frame from which CPU or memory pressure is a hint.
constexpr Fraction kPressureShare(0.1F);

// The share of the CPUs umbra may use below which its cgroup left CPUs to
// other processes.
constexpr Fraction kBusyShare(0.9F);

// The share of a device's render from which its slowdown is a hint.
constexpr Fraction kSlowedShare(0.1F);

// The share of a phase blocked on IO from which the phase is a hint.
constexpr Fraction kBlockedShare(0.5F);

// The share of segments sent again from which a link is a hint, and the
// least count of them. A few segments sent again in a short frame are
// noise.
constexpr Fraction kRetransmittedShare(0.01F);
constexpr std::uint64_t kRetransmitted = 100;

// The factor by which the remedy raises a memory limit above what the
// frame needed.
constexpr double kMemoryHeadroom = 1.5;

// A size as a number that may hold part of a byte, to divide into GiB.
using FractionalBytes = base::quantity::Quantity<base::quantity::Byte, double>;

// Returns the share of `whole` that `part` took.
Fraction ShareOf(PhaseTime part, PhaseTime whole) {
  return base::quantity::ShareOf(part.count(), whole.count());
}

// Returns `count` as a figure named `name`.
HintFigure CountFigure(std::string name, std::uint64_t count) {
  return {.name = std::move(name), .value = static_cast<double>(count)};
}

// Returns `size` as a figure named `name`, in bytes.
HintFigure BytesFigure(std::string name, Bytes size) {
  return CountFigure(std::move(name), size.Value());
}

// Returns `time` as a figure named `name`, in seconds.
HintFigure SecondsFigure(std::string name, PhaseTime time) {
  return {.name = std::move(name), .value = time.count()};
}

// Returns a remedy that says `why`, then the Podman command that sets the
// container's `option` to `value`.
std::string ContainerRemedy(std::string_view why, std::string_view option,
                            std::string_view value) {
  return std::format("{}\npodman run {}={} ...", why, option, value);
}

// Whether the cpu-limit rule fires for a frame that took `time`, over
// which the system was `system`.
bool IsCpuLimited(PhaseTime time, const base::machine::SystemFigures& system) {
  return system.cpu_limit.has_value() && system.cpus > 0 &&
         *system.cpu_limit < static_cast<double>(system.cpus) &&
         time >= kShortestPhase &&
         ShareOf(system.throttled, time) >= kThrottledShare;
}

// Returns the finding of the memory-limit hint. `peak_rss_bytes` is the
// frame's peak RSS. `system` is the system over the frame, which has a
// memory limit.
std::string MemoryFinding(Bytes peak_rss_bytes,
                          const base::machine::SystemFigures& system) {
  const std::string stalled =
      system.memory_stalled.has_value()
          ? std::format(
                ", waiting for memory {}",
                base::diagnostic::FormatDuration(*system.memory_stalled))
          : std::string();
  return std::format(
      "{} major page faults in the frame{}; the container's memory limit, "
      "{}, was reached {} {}, against a peak RSS of {}.",
      base::diagnostic::FormatCount(system.major_faults), stalled,
      system.memory_limit.value_or(Bytes()),
      base::diagnostic::FormatCount(system.memory_limit_reached),
      base::diagnostic::Plural(system.memory_limit_reached, "time", "times"),
      peak_rss_bytes);
}

// Returns the memory-limit hint of a frame whose peak RSS is
// `peak_rss_bytes`, over which the system was `system`. None when the rule
// does not fire.
std::optional<Hint> MemoryLimitHint(
    Bytes peak_rss_bytes, const base::machine::SystemFigures& system) {
  if (!system.memory_limit.has_value() || system.memory_limit_reached == 0 ||
      system.major_faults < kMajorFaults) {
    return std::nullopt;
  }
  const Bytes limit = *system.memory_limit;
  // `--memory=<n>g` counts GiB.
  const auto gibibytes = static_cast<std::uint64_t>(std::ceil(
      kMemoryHeadroom * (FractionalBytes(std::max(peak_rss_bytes, limit)) /
                         FractionalBytes(base::quantity::kGiB))));
  Hint hint{
      .rule = "memory-limit",
      .render_node = {},
      .device = {},
      .figures =
          {
              CountFigure("major_faults", system.major_faults),
              CountFigure("memory_limit_reached", system.memory_limit_reached),
              BytesFigure("memory_limit_bytes", limit),
              BytesFigure("peak_rss_bytes", peak_rss_bytes),
          },
      .finding = MemoryFinding(peak_rss_bytes, system),
      .remedy = ContainerRemedy(
          "Raise the container's memory limit half again above the larger of "
          "the two:",
          "--memory", std::format("{}g", gibibytes)),
  };
  if (system.memory_stalled.has_value()) {
    hint.figures.push_back(
        SecondsFigure("memory_stalled_seconds", *system.memory_stalled));
  }
  return hint;
}

// Returns the cpu-limit hint of a frame that took `time`, over which the
// system was `system`. None when the rule does not fire.
std::optional<Hint> CpuLimitHint(PhaseTime time,
                                 const base::machine::SystemFigures& system) {
  if (!system.cpu_limit.has_value() || !IsCpuLimited(time, system)) {
    return std::nullopt;
  }
  return Hint{
      .rule = "cpu-limit",
      .render_node = {},
      .device = {},
      .figures =
          {
              SecondsFigure("throttled_seconds", system.throttled),
              SecondsFigure("frame_seconds", time),
              {.name = "cpu_limit", .value = *system.cpu_limit},
              CountFigure("cpus", system.cpus),
          },
      .finding = std::format(
          "the container's CPU limit, {:g} CPUs, held umbra back {} of the "
          "frame's {} ({:.0}); its threads may run on {} CPUs.",
          *system.cpu_limit, base::diagnostic::FormatDuration(system.throttled),
          base::diagnostic::FormatDuration(time),
          ShareOf(system.throttled, time), system.cpus),
      .remedy = ContainerRemedy("Give the container the CPUs umbra runs on:",
                                "--cpus", std::to_string(system.cpus)),
  };
}

// Returns the cpu-pressure hint of a frame that took `time`, over which the
// system was `system`. None when the rule does not fire.
std::optional<Hint> CpuPressureHint(
    PhaseTime time, const base::machine::SystemFigures& system) {
  if (!system.cpu_pressure.has_value() || !system.cpu_usage.has_value() ||
      system.cpus == 0 || time < kShortestPhase ||
      ShareOf(*system.cpu_pressure, time) < kPressureShare ||
      IsCpuLimited(time, system)) {
    return std::nullopt;
  }
  const double usable =
      base::machine::UsableCpus(system.cpu_limit, system.cpus);
  const double used = system.cpu_usage->count() / time.count();
  if (base::quantity::ShareOf(used, usable) >= kBusyShare) {
    return std::nullopt;
  }
  return Hint{
      .rule = "cpu-pressure",
      .render_node = {},
      .device = {},
      .figures =
          {
              SecondsFigure("cpu_pressure_seconds", *system.cpu_pressure),
              SecondsFigure("cpu_usage_seconds", *system.cpu_usage),
              SecondsFigure("frame_seconds", time),
              {.name = "cpus", .value = usable},
          },
      .finding = std::format(
          "umbra's threads waited for a CPU {} of the frame's {} ({:.0}), "
          "while umbra used {:.1f} of the {:g} CPUs it may run on: other "
          "processes took the rest.",
          base::diagnostic::FormatDuration(*system.cpu_pressure),
          base::diagnostic::FormatDuration(time),
          ShareOf(*system.cpu_pressure, time), used, usable),
      .remedy =
          "Find the processes that take the CPUs, or render with umbra "
          "alone on the machine:\ntop -o %CPU",
  };
}

// Returns the memory-stall hint of a frame that took `time`, over which the
// system was `system`. None when the rule does not fire.
std::optional<Hint> MemoryStallHint(
    PhaseTime time, const base::machine::SystemFigures& system) {
  if (!system.memory_stalled.has_value() || time < kShortestPhase ||
      ShareOf(*system.memory_stalled, time) < kPressureShare ||
      system.major_faults < kMajorFaults || system.memory_limit_reached > 0) {
    return std::nullopt;
  }
  return Hint{
      .rule = "memory-stall",
      .render_node = {},
      .device = {},
      .figures =
          {
              SecondsFigure("memory_stalled_seconds", *system.memory_stalled),
              SecondsFigure("frame_seconds", time),
              CountFigure("major_faults", system.major_faults),
              CountFigure("memory_limit_reached", system.memory_limit_reached),
          },
      .finding = std::format(
          "{} major page faults in the frame, and umbra waited for memory {} "
          "of the frame's {} ({:.0}), with no memory limit reached: the "
          "machine's memory is short.",
          base::diagnostic::FormatCount(system.major_faults),
          base::diagnostic::FormatDuration(*system.memory_stalled),
          base::diagnostic::FormatDuration(time),
          ShareOf(*system.memory_stalled, time)),
      .remedy =
          "Find the processes that hold the memory, and whether the "
          "machine swaps (columns si and so):\nps -eo rss,comm "
          "--sort=-rss\nvmstat 1",
  };
}

// Whether a phase reads its file or writes it.
enum class IoDirection : std::uint8_t {
  // The phase reads: the load of the stage.
  kRead,
  // The phase writes: a product's write.
  kWrite,
};

// A phase that reads or writes a file, as the IO rules read it.
struct IoPhase {
  // The phase's rule: "load-io" or "write-io".
  std::string_view rule;
  // The phase's name in a sentence ("loading the stage").
  std::string name;
  // Whether the phase reads or writes its file.
  IoDirection direction = IoDirection::kRead;
  // The phase's time.
  PhaseTime time{};
  // The IO over the phase's time.
  base::machine::IoFigures io;
  // The file system that the phase's file is on.
  base::machine::FileSystem file_system;
};

// Returns the bytes that `phase` itself moved: those it read, or those it
// wrote.
Bytes OwnBytesOf(const IoPhase& phase) {
  return phase.direction == IoDirection::kRead ? phase.io.read_bytes
                                               : phase.io.written_bytes;
}

// Returns the remedy of an IO hint of `phase`. On a mount, the remedy is
// a local disk, or a command that measures the mount's throughput. On a
// network mount, it measures the link's speed too. On a local disk, the
// remedy is a command that measures the disk.
std::string IoRemedy(const IoPhase& phase) {
  const bool reads = phase.direction == IoDirection::kRead;
  if (phase.file_system.kind == base::machine::FileSystemKind::kLocalDisk) {
    return std::format(
        "Measure the disk while umbra renders:\niostat -x 1\nA %util near "
        "100 with an {} above a few ms means the disk is the limit: {} a "
        "faster disk.",
        reads ? "r_await" : "w_await",
        reads ? "put the scene on" : "write the run to");
  }
  const bool network =
      phase.file_system.kind == base::machine::FileSystemKind::kNetworkMount;
  return std::format(
      "{}, or measure the mount's {} throughput{}:\n{}{}",
      reads ? "Render from a copy of the scene on a local disk"
            : "Write the run to a local disk",
      reads ? "read" : "write", network ? " against the link's" : "",
      reads ? "dd if=<file> of=/dev/null bs=1M"
            : "dd if=/dev/zero of=<directory>/umbra-test bs=1M count=1024 "
              "oflag=direct",
      network ? "\nethtool <interface> | grep Speed" : "");
}

// Returns what explains the IO hint of `phase`, after its blocked share:
// the bytes umbra moved on a local disk, or the mount its file is on.
std::string IoCause(const IoPhase& phase) {
  switch (phase.file_system.kind) {
    case base::machine::FileSystemKind::kNetworkMount:
      return std::format("; its file is on a network mount ({})",
                         phase.file_system.type);
    case base::machine::FileSystemKind::kOtherMount:
      return std::format("; its file is on a {} mount", phase.file_system.type);
    case base::machine::FileSystemKind::kLocalDisk:
      break;
  }
  return std::format(", while umbra {} {}",
                     phase.direction == IoDirection::kRead ? "read" : "wrote",
                     OwnBytesOf(phase));
}

// Returns the figures that an IO hint of `phase` read. The PSI time and
// the sampled time of the file's resource come first, each when it has a
// source.
std::vector<HintFigure> IoFiguresOf(const IoPhase& phase) {
  const bool reads = phase.direction == IoDirection::kRead;
  std::vector<HintFigure> figures;
  if (phase.io.blocked.has_value()) {
    figures.push_back(SecondsFigure("blocked_seconds", *phase.io.blocked));
  }
  if (const auto sampled =
          base::machine::SampledBlockedOn(phase.io, phase.file_system)) {
    const bool disk = base::machine::WaitResourceOf(phase.file_system) ==
                      base::machine::WaitResource::kDisk;
    figures.push_back(SecondsFigure(disk ? "sampled_disk_blocked_seconds"
                                         : "sampled_network_blocked_seconds",
                                    *sampled));
  }
  figures.push_back(SecondsFigure("phase_seconds", phase.time));
  figures.push_back(
      BytesFigure(reads ? "read_bytes" : "written_bytes", OwnBytesOf(phase)));
  figures.push_back(CountFigure("major_faults", phase.io.major_faults));
  return figures;
}

// Returns the IO hint of `phase`. None when the rule does not fire. On a
// local disk, umbra must have moved bytes or faulted pages in too.
std::optional<Hint> IoHint(const IoPhase& phase) {
  const std::optional<PhaseTime> blocked =
      base::machine::BlockedOn(phase.io, phase.file_system);
  if (phase.time < kShortestPhase || !blocked.has_value() ||
      ShareOf(*blocked, phase.time) < kBlockedShare ||
      (phase.file_system.kind == base::machine::FileSystemKind::kLocalDisk &&
       OwnBytesOf(phase) == Bytes() && phase.io.major_faults == 0)) {
    return std::nullopt;
  }
  return Hint{
      .rule = std::string(phase.rule),
      .render_node = {},
      .device = {},
      .figures = IoFiguresOf(phase),
      .finding =
          std::format("{} was blocked on IO {} of its {} ({:.0}){}.",
                      phase.name, base::diagnostic::FormatDuration(*blocked),
                      base::diagnostic::FormatDuration(phase.time),
                      ShareOf(*blocked, phase.time), IoCause(phase)),
      .remedy = IoRemedy(phase),
  };
}

// The share of the render time from which a render node's devices,
// waiting for their films on a capped buffer, are a hint.
constexpr Fraction kFilmWaitShare(0.1F);

// Returns the network-buffer hint of `link`. None when the rule does not
// fire.
std::optional<Hint> NetworkBufferHint(const NodeLink& link) {
  if (link.rendering < kShortestPhase ||
      ShareOf(link.film_wait, link.rendering) < kFilmWaitShare ||
      !link.buffer_ceiling.has_value() ||
      *link.buffer_ceiling >= link.buffer_wanted) {
    return std::nullopt;
  }
  return Hint{
      .rule = "network-buffer",
      .render_node = link.render_node,
      .device = {},
      .figures =
          {
              SecondsFigure("film_wait_seconds", link.film_wait),
              SecondsFigure("render_seconds", link.rendering),
              BytesFigure("received_bytes", link.received_bytes),
              BytesFigure("buffer_wanted_bytes", link.buffer_wanted),
              BytesFigure("buffer_ceiling_bytes", *link.buffer_ceiling),
          },
      .finding = std::format(
          "the devices of {} waited {} of their {} of render ({:.0}) for a "
          "film still being sent, {} received from it in the frame; umbra "
          "wants {} for the connection's buffers, and a kernel caps them at "
          "{}.",
          link.render_node, base::diagnostic::FormatDuration(link.film_wait),
          base::diagnostic::FormatDuration(link.rendering),
          ShareOf(link.film_wait, link.rendering), link.received_bytes,
          link.buffer_wanted, *link.buffer_ceiling),
      .remedy = std::format(
          "Raise the kernel's limits to the size umbra asks for, on this "
          "machine and on {}:\nsysctl -w net.core.rmem_max={} "
          "net.core.wmem_max={}",
          link.render_node, link.buffer_wanted.Value(),
          link.buffer_wanted.Value()),
  };
}

// Returns the retransmissions hint of `link`. None when the rule does not
// fire.
std::optional<Hint> RetransmissionsHint(const NodeLink& link) {
  const Fraction share =
      base::quantity::ShareOf(link.segments_retransmitted, link.segments_sent);
  if (link.segments_retransmitted < kRetransmitted ||
      share < kRetransmittedShare) {
    return std::nullopt;
  }
  return Hint{
      .rule = "retransmissions",
      .render_node = link.render_node,
      .device = {},
      .figures =
          {
              CountFigure("segments_sent", link.segments_sent),
              CountFigure("segments_retransmitted",
                          link.segments_retransmitted),
          },
      .finding = std::format(
          "{:.1} of the TCP segments sent to {} during the frame were "
          "sent again ({} of {}); a healthy link sends almost none again.",
          share, link.render_node,
          base::diagnostic::FormatCount(link.segments_retransmitted),
          base::diagnostic::FormatCount(link.segments_sent)),
      .remedy =
          std::format("Check the link and its MTU, on this machine and on {}:\n"
                      "ethtool -S <interface> | grep -iE 'err|drop'\n"
                      "ip link show <interface>\ntracepath {}",
                      link.render_node, link.render_node),
  };
}

// Returns the fewest render nodes of `spread` whose announced devices are
// at least as many as its passes. The count takes the render nodes of the
// most devices first, and is at least one.
std::uint64_t RenderNodesThatSuffice(const PassSpread& spread) {
  std::vector<std::uint64_t> devices = spread.announced;
  std::ranges::sort(devices, std::greater<>());
  // A pass keeps one device busy, so the passes count against the devices.
  const std::uint64_t passes = spread.passes.Value();
  std::uint64_t taken = 0;
  std::uint64_t nodes = 0;
  for (const std::uint64_t count : devices) {
    if (taken >= passes && nodes > 0) {
      break;
    }
    taken += count;
    ++nodes;
  }
  return std::max<std::uint64_t>(nodes, 1);
}

// Returns the remedy of the too-few-passes hint of `spread`.
std::string TooFewPassesRemedy(const PassSpread& spread) {
  const std::uint64_t nodes = RenderNodesThatSuffice(spread);
  return std::format(
      "Join fewer render nodes to --cluster: {} {} of the most devices "
      "{} for {} {};\nor spread the frames over machines, with "
      "--frames=A..B on each.",
      base::diagnostic::FormatCount(nodes),
      base::diagnostic::Plural(nodes, "render node", "render nodes"),
      nodes == 1 ? "suffices" : "suffice",
      base::diagnostic::FormatCount(spread.passes.Value()),
      base::diagnostic::Plural(spread.passes.Value(), "pass", "passes"));
}

// Returns the remedy of the film-interval hint of `budget`, among `nodes`
// render nodes. A run of several frames is told to render as a render
// farm. A run of one frame is told to join fewer render nodes.
std::string FilmIntervalRemedy(const FilmBudget& budget, std::uint64_t nodes) {
  if (budget.frames > base::quantity::FrameCount(1)) {
    return "Render the frames as a render farm: split them across machines, "
           "or smaller clusters, each rendering frames of its own with "
           "--frames=A..B.";
  }
  const auto fewer = std::max<std::uint64_t>(
      static_cast<std::uint64_t>(
          std::floor(static_cast<double>(nodes) * budget.longest.count() /
                     budget.wanted.count())),
      1);
  return std::format(
      "Join fewer render nodes to --cluster: at most {} {} the films within "
      "{:.0} of the coordinator node's time.",
      base::diagnostic::FormatCount(fewer), fewer == 1 ? "keeps" : "keep",
      budget.budget);
}

// Appends `hint` to `hints`, when there is one.
void Add(std::vector<Hint>& hints, std::optional<Hint> hint) {
  if (hint.has_value()) {
    hints.push_back(std::move(*hint));
  }
}

// Appends the IO hints of `frame` to `hints`. The load's hint comes first,
// from the load that `context` holds for the first frame only. Then comes
// each product's write's hint.
void AddIoHints(const FrameStatistics& frame, const HintContext& context,
                std::vector<Hint>& hints) {
  if (context.load.has_value()) {
    Add(hints, IoHint({
                   .rule = "load-io",
                   .name = "loading the stage",
                   .direction = IoDirection::kRead,
                   .time = context.load->time,
                   .io = context.load->io,
                   .file_system = context.scene_file_system,
               }));
  }
  for (std::size_t index = 0; index < frame.products.size(); ++index) {
    const ProductStatistics& product = frame.products.at(index);
    const base::machine::FileSystem file_system =
        index < context.product_file_systems.size()
            ? context.product_file_systems.at(index)
            : base::machine::FileSystem{};
    Add(hints, IoHint({
                   .rule = "write-io",
                   .name = std::format("writing {}", product.file),
                   .direction = IoDirection::kWrite,
                   .time = product.write.time,
                   .io = product.write.io,
                   .file_system = file_system,
               }));
  }
}

// Appends the checkpoint-io hint of `context`'s checkpoints to `hints`:
// that of the first checkpoint that fires it. A frame writes each finding
// once.
void AddCheckpointHint(const HintContext& context, std::vector<Hint>& hints) {
  for (const CheckpointWriteStatistics& checkpoint : context.checkpoints) {
    if (auto hint = IoHint({
            .rule = "checkpoint-io",
            .name = "writing the checkpoint",
            .direction = IoDirection::kWrite,
            .time = checkpoint.time,
            .io = checkpoint.io,
            .file_system = context.checkpoint_file_system,
        })) {
      hints.push_back(*std::move(hint));
      return;
    }
  }
}

}  // namespace

std::vector<Hint> HintsOf(const FrameStatistics& frame,
                          const HintContext& context) {
  std::vector<Hint> hints;
  Add(hints, MemoryLimitHint(frame.peak_rss_bytes, context.system));
  Add(hints, MemoryStallHint(frame.time, context.system));
  Add(hints, CpuLimitHint(frame.time, context.system));
  Add(hints, CpuPressureHint(frame.time, context.system));
  AddIoHints(frame, context, hints);
  AddCheckpointHint(context, hints);
  return hints;
}

std::vector<Hint> LinkHintsOf(const NodeLink& link) {
  std::vector<Hint> hints;
  Add(hints, NetworkBufferHint(link));
  Add(hints, RetransmissionsHint(link));
  return hints;
}

std::optional<Hint> TooFewPassesHint(const PassSpread& spread) {
  // A pass keeps one device busy, so the passes count against the devices.
  const std::uint64_t passes = spread.passes.Value();
  if (passes >= spread.devices || spread.render < kShortestPhase) {
    return std::nullopt;
  }
  const std::uint64_t idle = spread.devices - passes;
  return Hint{
      .rule = "too-few-passes",
      .render_node = {},
      .device = {},
      .figures =
          {
              CountFigure("passes", passes),
              CountFigure("devices", spread.devices),
              CountFigure("idle_devices", idle),
          },
      .finding = std::format(
          "the frame has {} {} for {} devices that fit it: {} {} had none "
          "to render.",
          base::diagnostic::FormatCount(passes),
          base::diagnostic::Plural(passes, "pass", "passes"),
          base::diagnostic::FormatCount(spread.devices),
          base::diagnostic::FormatCount(idle),
          base::diagnostic::Plural(idle, "device", "devices")),
      .remedy = TooFewPassesRemedy(spread),
  };
}

std::optional<Hint> FilmIntervalHint(const FilmBudget& budget) {
  if (budget.wanted <= budget.longest || budget.film <= PhaseTime{}) {
    return std::nullopt;
  }
  const Fraction fold_share = ShareOf(budget.fold, budget.film);
  const Fraction receive_share(1.0F - fold_share.Value());
  const bool folding = fold_share > receive_share;
  const std::uint64_t nodes = std::max<std::uint64_t>(budget.render_nodes, 1);
  return Hint{
      .rule = "film-interval",
      .render_node = budget.render_node,
      .device = {},
      .figures =
          {
              SecondsFigure("film_seconds", budget.film),
              SecondsFigure("fold_seconds", budget.fold),
              SecondsFigure("film_interval_wanted_seconds", budget.wanted),
              CountFigure("render_nodes", nodes),
          },
      .finding = std::format(
          "{}'s films took {} each from the coordinator node's grant to their "
          "fold, {:.0} of it {}: keeping the films of {} {} within {:.0} of "
          "the "
          "coordinator node's time needs a film interval of {:.0f} s, beyond "
          "the "
          "longest, {:.0f} s, at which it was held.",
          budget.render_node, base::diagnostic::FormatDuration(budget.film),
          folding ? fold_share : receive_share,
          folding ? "folding them" : "receiving them",
          base::diagnostic::FormatCount(nodes),
          base::diagnostic::Plural(nodes, "render node", "render nodes"),
          budget.budget, budget.wanted.count(), budget.longest.count()),
      .remedy = FilmIntervalRemedy(budget, nodes),
  };
}

std::optional<Hint> DeviceThrottledHint(const DeviceThrottle& throttle) {
  const PhaseTime slowed = throttle.thermal + throttle.power;
  if (throttle.rendering < kShortestPhase ||
      ShareOf(slowed, throttle.rendering) < kSlowedShare) {
    return std::nullopt;
  }
  const std::string_view reason =
      ThrottleReasonOf(throttle.thermal, throttle.power);
  const bool power = reason == "power";
  return Hint{
      .rule = "device-throttled",
      .render_node = throttle.render_node,
      .device = throttle.device,
      .figures =
          {
              SecondsFigure("throttled_seconds", slowed),
              SecondsFigure("thermal_seconds", throttle.thermal),
              SecondsFigure("power_seconds", throttle.power),
              SecondsFigure("render_seconds", throttle.rendering),
          },
      .finding = std::format(
          "{} of {} ran slowed down {} of its {} of render ({:.0}), most of it "
          "{}.",
          throttle.device, throttle.render_node,
          base::diagnostic::FormatDuration(slowed),
          base::diagnostic::FormatDuration(throttle.rendering),
          ShareOf(slowed, throttle.rendering),
          power ? "at its power cap" : "too hot"),
      .remedy = power ? "Check the GPU's power limit, and raise it up to its "
                        "maximum:\nnvidia-smi -q -d POWER\nnvidia-smi -pl "
                        "<watts>"
                      : "Check the machine's cooling, and the device's "
                        "temperature:\nsensors\nnvidia-smi -q -d TEMPERATURE",
  };
}

std::string_view ThrottleReasonOf(PhaseTime thermal, PhaseTime power) {
  if (thermal + power <= PhaseTime{}) {
    return {};
  }
  return power > thermal ? "power" : "thermal";
}

bool IsSameFinding(const Hint& hint, const Hint& other) {
  return hint.rule == other.rule && hint.render_node == other.render_node &&
         hint.device == other.device;
}

std::string HintLine(const Hint& hint) {
  std::string line = "hint: " + hint.finding;
  std::string_view remedy = hint.remedy;
  while (!remedy.empty()) {
    const std::size_t end = remedy.find('\n');
    line += "\n      ";
    line += remedy.substr(0, end);
    remedy = end == std::string_view::npos ? std::string_view()
                                           : remedy.substr(end + 1);
  }
  return line;
}

}  // namespace umbra::contract::metric
