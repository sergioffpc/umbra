// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each rule reads its figures and words its hint. What the rules are,
// and why each needs two figures that agree: see
// include/umbra/delegate/hints.h.
//
// 1. memory-limit: the cgroup reached its memory limit (memory.events) and
//    umbra's threads read pages back from the disk (major faults). At the
//    limit the kernel reclaims the cgroup's pages, its page cache counted,
//    so the limit was below what the frame needed, the peak RSS and the
//    files it read together. The remedy raises it half again above the
//    larger of the limit and the peak RSS, in whole GiB.
// 2. cpu-limit: the cgroup's quota (cpu.max) is below the CPUs umbra may
//    run on, and its throttled time (cpu.stat) is a share of the frame's.
//    The remedy is a quota of every CPU umbra runs on.
// 3. load-io and write-io: the cgroup was stalled on IO (io.pressure) for
//    a share of the phase, while umbra itself read or wrote (getrusage), or
//    its file is on a network mount (statfs).
// 4. network-buffer: for each worker of the commit and of each product's
//    render, the time its connections spent moving bytes is a share of the
//    phase, and this machine's kernel caps the data connection's buffer in
//    that direction below the size umbra wants: the commit sends the change
//    set, the render receives the film. A sender may have at most a
//    receive window of bytes unacknowledged, so a buffer below the link's
//    bandwidth-delay product caps the rate at buffer / round trip
//    (include/umbra/cluster/tcp_transport.h).
// 5. retransmissions: for each worker of each phase, the share of the TCP
//    segments sent to it that were sent again.

#include "umbra/delegate/hints.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plural.h"
#include "umbra/core/io_wait.h"
#include "umbra/core/number_format.h"
#include "umbra/core/system_figures.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/device/worker_figures.h"

namespace umbra::delegate {
namespace {

// The shortest phase a hint is given for: one shorter is not worth a
// change of the system.
constexpr PhaseTime kShortestPhase{1.0};

// The major page faults of a frame from which a memory limit reached is a
// hint: a cold page cache faults a few hundred.
constexpr std::uint64_t kMajorFaults = 1000;

// The share of the frame from which a CPU limit's throttling is a hint.
constexpr double kThrottledShare = 0.1;

// The share of a phase blocked on IO from which it is a hint.
constexpr double kBlockedShare = 0.5;

// The share of a phase a worker's connections took from which a capped
// buffer is a hint.
constexpr double kNetworkShare = 0.5;

// The share of segments sent again from which a link is a hint, and the
// least count of them: a few in a short phase are noise.
constexpr double kRetransmittedShare = 0.01;
constexpr std::uint64_t kRetransmitted = 100;

// How far above what a frame needed a memory limit is raised.
constexpr double kMemoryHeadroom = 1.5;

// The bytes of a GiB, the unit of `--memory=<n>g`.
constexpr double kGibibyte = 1024.0 * 1024.0 * 1024.0;

// `part` over `whole`, 0 for no whole.
double ShareOf(double part, double whole) {
  return whole > 0.0 ? part / whole : 0.0;
}

// `share` as a whole percentage ("54").
std::int64_t PercentOf(double share) { return std::llround(share * 100.0); }

// `count` as a figure.
HintFigure CountFigure(std::string name, std::uint64_t count) {
  return {.name = std::move(name), .value = static_cast<double>(count)};
}

// `time` as a figure, in seconds.
HintFigure SecondsFigure(std::string name, PhaseTime time) {
  return {.name = std::move(name), .value = time.count()};
}

// A remedy that sets `option` of a container to `value`, for each of the
// two engines that run one.
std::string ContainerRemedy(std::string_view why, std::string_view option,
                            std::string_view value) {
  return std::format("{}\npodman run {}={} ...\ndocker run {}={} ...", why,
                     option, value, option, value);
}

// What the memory-limit hint found, for a frame whose peak RSS is
// `peak_rss_bytes`, over which the system was `system`, with a limit.
std::string MemoryFinding(std::uint64_t peak_rss_bytes,
                          const core::SystemFigures& system) {
  const std::string stalled =
      system.memory_stalled.has_value()
          ? std::format(", waiting for memory {}",
                        core::FormatDuration(*system.memory_stalled))
          : std::string();
  return std::format(
      "{} major page faults in the frame{}; the container's memory limit, "
      "{}, was reached {} {}, against a peak RSS of {}.",
      core::FormatCount(system.major_faults), stalled,
      core::FormatBytes(system.memory_limit.value_or(0)),
      core::FormatCount(system.memory_limit_reached),
      internal::Plural(system.memory_limit_reached, "time", "times"),
      core::FormatBytes(peak_rss_bytes));
}

// The memory-limit hint of a frame whose peak RSS is `peak_rss_bytes`,
// over which the system was `system`; none when it does not fire.
std::optional<Hint> MemoryLimitHint(std::uint64_t peak_rss_bytes,
                                    const core::SystemFigures& system) {
  if (!system.memory_limit.has_value() || system.memory_limit_reached == 0 ||
      system.major_faults < kMajorFaults) {
    return std::nullopt;
  }
  const std::uint64_t limit = *system.memory_limit;
  const auto gibibytes = static_cast<std::uint64_t>(std::ceil(
      kMemoryHeadroom * static_cast<double>(std::max(peak_rss_bytes, limit)) /
      kGibibyte));
  Hint hint{
      .rule = "memory-limit",
      .worker = {},
      .figures =
          {
              CountFigure("major_faults", system.major_faults),
              CountFigure("memory_limit_reached", system.memory_limit_reached),
              CountFigure("memory_limit_bytes", limit),
              CountFigure("peak_rss_bytes", peak_rss_bytes),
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

// The cpu-limit hint of a frame of `time`, over which the system was
// `system`; none when it does not fire.
std::optional<Hint> CpuLimitHint(PhaseTime time,
                                 const core::SystemFigures& system) {
  if (!system.cpu_limit.has_value() || system.cpus == 0 ||
      *system.cpu_limit >= static_cast<double>(system.cpus) ||
      time < kShortestPhase ||
      system.throttled.count() < kThrottledShare * time.count()) {
    return std::nullopt;
  }
  return Hint{
      .rule = "cpu-limit",
      .worker = {},
      .figures =
          {
              SecondsFigure("throttled_seconds", system.throttled),
              SecondsFigure("frame_seconds", time),
              {.name = "cpu_limit", .value = *system.cpu_limit},
              CountFigure("cpus", system.cpus),
          },
      .finding = std::format(
          "the container's CPU limit, {:g} CPUs, held umbra back {} of the "
          "frame's {} ({}%); its threads may run on {} CPUs.",
          *system.cpu_limit, core::FormatDuration(system.throttled),
          core::FormatDuration(time),
          PercentOf(ShareOf(system.throttled.count(), time.count())),
          system.cpus),
      .remedy = ContainerRemedy("Give the container the CPUs umbra runs on:",
                                "--cpus", std::to_string(system.cpus)),
  };
}

// Whether a phase reads its file or writes it.
enum class IoDirection : std::uint8_t {
  // It reads: the load.
  kRead,
  // It writes: a product's write.
  kWrite,
};

// A phase that reads or writes a file, as the IO rules read it.
struct IoPhase {
  // Its rule: "load-io" or "write-io".
  std::string_view rule;
  // Its name in a sentence ("loading the stage").
  std::string name;
  // Whether it reads or writes.
  IoDirection direction = IoDirection::kRead;
  // Its time.
  PhaseTime time{};
  // Its IO over that time.
  core::IoFigures io;
  // The network file system its file is on; empty on a local one.
  std::string_view file_system;
};

// The bytes `phase` itself moved: those it read, or wrote.
std::uint64_t OwnBytesOf(const IoPhase& phase) {
  return phase.direction == IoDirection::kRead ? phase.io.read_bytes
                                               : phase.io.written_bytes;
}

// The remedy of an IO hint of `phase`.
std::string IoRemedy(const IoPhase& phase) {
  const bool reads = phase.direction == IoDirection::kRead;
  if (!phase.file_system.empty()) {
    return reads ? "Render from a copy of the scene on a local disk, or "
                   "measure the mount's read throughput against the link's:\n"
                   "dd if=<file> of=/dev/null bs=1M\n"
                   "ethtool <interface> | grep Speed"
                 : "Write the run to a local disk, or measure the mount's "
                   "write throughput against the link's:\n"
                   "dd if=/dev/zero of=<directory>/umbra-test bs=1M "
                   "count=1024 oflag=direct\n"
                   "ethtool <interface> | grep Speed";
  }
  return std::format(
      "Measure the disk while umbra renders:\niostat -x 1\nA %util near "
      "100 with an {} above a few ms means the disk is the limit: {} a "
      "faster disk.",
      reads ? "r_await" : "w_await",
      reads ? "put the scene on" : "write the run to");
}

// The IO hint of `phase`; none when it does not fire.
std::optional<Hint> IoHint(const IoPhase& phase) {
  if (phase.time < kShortestPhase || !phase.io.blocked.has_value() ||
      phase.io.blocked->count() < kBlockedShare * phase.time.count() ||
      (phase.file_system.empty() && OwnBytesOf(phase) == 0 &&
       phase.io.major_faults == 0)) {
    return std::nullopt;
  }
  const bool reads = phase.direction == IoDirection::kRead;
  const std::string cause =
      phase.file_system.empty()
          ? std::format(", while umbra {} {}", reads ? "read" : "wrote",
                        core::FormatBytes(OwnBytesOf(phase)))
          : std::format("; its file is on a network mount ({})",
                        phase.file_system);
  return Hint{
      .rule = std::string(phase.rule),
      .worker = {},
      .figures =
          {
              SecondsFigure("blocked_seconds", *phase.io.blocked),
              SecondsFigure("phase_seconds", phase.time),
              CountFigure(reads ? "read_bytes" : "written_bytes",
                          OwnBytesOf(phase)),
              CountFigure("major_faults", phase.io.major_faults),
          },
      .finding = std::format(
          "{} was blocked on IO {} of its {} ({}%){}.", phase.name,
          core::FormatDuration(*phase.io.blocked),
          core::FormatDuration(phase.time),
          PercentOf(ShareOf(phase.io.blocked->count(), phase.time.count())),
          cause),
      .remedy = IoRemedy(phase),
  };
}

// Whether a phase of a distributed render sends to the workers or
// receives from them, as most of its bytes go.
enum class Flow : std::uint8_t {
  // It sends: the commit's change set.
  kSend,
  // It receives: a product's films.
  kReceive,
};

// A phase in which workers took part, as the network rules read it.
struct WorkerPhase {
  // Its name in a sentence ("the commit").
  std::string name;
  // Which way most of its bytes go.
  Flow flow = Flow::kSend;
  // Its time.
  PhaseTime time{};
  // The workers' parts of it.
  std::span<const device::WorkerFigures> workers;
};

// The bytes of `worker`'s part of `phase` that went the phase's way.
std::uint64_t FlowBytesOf(const WorkerPhase& phase,
                          const device::WorkerFigures& worker) {
  return phase.flow == Flow::kSend ? worker.sent_bytes : worker.received_bytes;
}

// What the network-buffer hint of `worker`'s part of `phase` found, its
// buffer capped at `ceiling`.
std::string NetworkFinding(const WorkerPhase& phase,
                           const device::WorkerFigures& worker,
                           std::uint64_t ceiling) {
  const bool sends = phase.flow == Flow::kSend;
  const PhaseTime network = worker.network;
  const std::uint64_t bytes = FlowBytesOf(phase, worker);
  const auto rate = static_cast<std::uint64_t>(
      ShareOf(static_cast<double>(bytes), network.count()));
  return std::format(
      "the connections to {} took {} of {}'s {} ({}%) {} {}, at {}/s; umbra "
      "wants {} for the data connection's {} buffer, and this machine's "
      "kernel caps it at {}.",
      worker.name, core::FormatDuration(network), phase.name,
      core::FormatDuration(phase.time),
      PercentOf(ShareOf(network.count(), phase.time.count())),
      sends ? "sending" : "receiving", core::FormatBytes(bytes),
      core::FormatBytes(rate), core::FormatBytes(worker.buffer_wanted),
      sends ? "send" : "receive", core::FormatBytes(ceiling));
}

// The network-buffer hint of `worker`'s part of `phase`; none when it does
// not fire.
std::optional<Hint> NetworkBufferHint(const WorkerPhase& phase,
                                      const device::WorkerFigures& worker) {
  const auto ceiling = phase.flow == Flow::kSend
                           ? worker.send_buffer_ceiling
                           : worker.receive_buffer_ceiling;
  const PhaseTime network = worker.network;
  if (phase.time < kShortestPhase ||
      network.count() < kNetworkShare * phase.time.count() ||
      !ceiling.has_value() || *ceiling >= worker.buffer_wanted) {
    return std::nullopt;
  }
  return Hint{
      .rule = "network-buffer",
      .worker = worker.name,
      .figures =
          {
              SecondsFigure("network_seconds", network),
              SecondsFigure("phase_seconds", phase.time),
              CountFigure("bytes", FlowBytesOf(phase, worker)),
              CountFigure("buffer_wanted_bytes", worker.buffer_wanted),
              CountFigure("buffer_ceiling_bytes", *ceiling),
          },
      .finding = NetworkFinding(phase, worker, *ceiling),
      .remedy = std::format(
          "Raise the kernel's limits to the size umbra asks for, on this "
          "machine and on {}:\nsysctl -w net.core.rmem_max={} "
          "net.core.wmem_max={}",
          worker.name, worker.buffer_wanted, worker.buffer_wanted),
  };
}

// The retransmissions hint of `worker`'s part of `phase`; none when it
// does not fire.
std::optional<Hint> RetransmissionsHint(const WorkerPhase& phase,
                                        const device::WorkerFigures& worker) {
  const double share =
      ShareOf(static_cast<double>(worker.segments_retransmitted),
              static_cast<double>(worker.segments_sent));
  if (worker.segments_retransmitted < kRetransmitted ||
      share < kRetransmittedShare) {
    return std::nullopt;
  }
  return Hint{
      .rule = "retransmissions",
      .worker = worker.name,
      .figures =
          {
              CountFigure("segments_sent", worker.segments_sent),
              CountFigure("segments_retransmitted",
                          worker.segments_retransmitted),
          },
      .finding = std::format(
          "{:.1f}% of the TCP segments sent to {} during {} were sent again "
          "({} of {}); a healthy link sends almost none again.",
          share * 100.0, worker.name, phase.name,
          core::FormatCount(worker.segments_retransmitted),
          core::FormatCount(worker.segments_sent)),
      .remedy =
          std::format("Check the link and its MTU, on this machine and on {}:\n"
                      "ethtool -S <interface> | grep -iE 'err|drop'\n"
                      "ip link show <interface>\ntracepath {}",
                      worker.name, worker.name),
  };
}

// The phases of `frame` in which workers took part: the commit, then each
// product's render; none without workers.
std::vector<WorkerPhase> WorkerPhasesOf(const FrameStatistics& frame) {
  std::vector<WorkerPhase> phases;
  if (!frame.commit.workers.empty()) {
    phases.push_back({
        .name = "the commit",
        .flow = Flow::kSend,
        .time = frame.commit.time,
        .workers = frame.commit.workers,
    });
  }
  for (const ProductStatistics& product : frame.products) {
    if (!product.render.workers.empty()) {
      phases.push_back({
          .name = std::format("the render of {}", product.file),
          .flow = Flow::kReceive,
          .time = product.render.time,
          .workers = product.render.workers,
      });
    }
  }
  return phases;
}

// Appends `hint` to `hints`, when there is one.
void Add(std::vector<Hint>& hints, std::optional<Hint> hint) {
  if (hint.has_value()) {
    hints.push_back(std::move(*hint));
  }
}

// Appends the IO hints of `frame`: its load's, given in `context` for the
// first frame, then each product's write's.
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
    const std::string_view file_system =
        index < context.product_file_systems.size()
            ? std::string_view(context.product_file_systems.at(index))
            : std::string_view();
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

}  // namespace

std::vector<Hint> HintsOf(const FrameStatistics& frame,
                          const HintContext& context) {
  std::vector<Hint> hints;
  Add(hints, MemoryLimitHint(frame.peak_rss_bytes, context.system));
  Add(hints, CpuLimitHint(frame.time, context.system));
  AddIoHints(frame, context, hints);
  const std::vector<WorkerPhase> phases = WorkerPhasesOf(frame);
  for (const WorkerPhase& phase : phases) {
    for (const device::WorkerFigures& worker : phase.workers) {
      Add(hints, NetworkBufferHint(phase, worker));
    }
  }
  for (const WorkerPhase& phase : phases) {
    for (const device::WorkerFigures& worker : phase.workers) {
      Add(hints, RetransmissionsHint(phase, worker));
    }
  }
  return hints;
}

bool IsSameFinding(const Hint& hint, const Hint& other) {
  return hint.rule == other.rule && hint.worker == other.worker;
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

}  // namespace umbra::delegate
