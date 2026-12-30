// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra render` starts, coordinates and ends its run.
// apps/umbra/commands/render.h gives the steps, and says why there are two
// processes.
//
// Why the fork comes first. fork copies the process, but only the thread that
// calls it. Suppose that another thread holds a lock at that moment. The copy
// of the lock is held too, and in the child no thread is left to release it.
// The child would wait for it forever. So the child of a process with threads
// may call only async-signal-safe functions, a short list that is safe even
// then, until it runs another program with exec (POSIX, fork(2)). oneTBB,
// OpenUSD and CUDA all start threads and take locks as they initialize. So the
// order is:
//
// 1. The parent reads its command line and opens its listening sockets. Neither
//    starts a thread.
// 2. The parent forks.
// 3. Each process starts oneTBB and initializes its own libraries.
//
// The child calls the entry point of the render node
// (apps/umbra/commands/join.h) without exec. The arguments are already read,
// and the child closes its copies of the listening sockets.
//
// One writer on the terminal. The parent draws its progress line in place, over
// and over. A second process that writes there would break the line
// (apps/umbra/stderr_output.h). So the child then writes through the parent:
//
// 1. The parent opens a pipe before the fork. A pipe has two ends: what is
//    written to one is read from the other. It starts no thread.
// 2. The child makes the write end its stderr, and closes the read end.
// 3. The parent closes the write end, and relays the read end from a thread of
//    its own (apps/umbra/stderr_relay.h). The thread starts after the fork. It
//    writes each line of the child above the progress line.
// 4. At the run's end, the parent waits for the child to end, or kills it. Then
//    it writes what the pipe still holds.
//
// Off a terminal, and with -q, no line is drawn in place. The child then
// inherits the parent's stderr, and both write there.
//
// How a signal stops the run. A signal interrupts a thread anywhere, even
// inside a function that holds a lock. So the function that handles it, the
// handler, may also call only async-signal-safe functions. It is given no
// pointer to the run, so it reaches it through a global, run_control. The
// handler does little:
//
// - It counts SIGINT. The coordinator node looks at the count, and cancels the
//   run once a second SIGINT follows the first within 5 s
//   (include/umbra/coordinator/run/cancel_confirmation.h).
// - For SIGTERM and SIGTSTP, it asks the run to suspend.
// - Once the run stops, by suspend or cancel, a signal changes nothing. The
//   handler then says so on stderr itself, with write(2), which is
//   async-signal-safe. Its line names Ctrl-\ (SIGQUIT), the one key that ends
//   umbra at once (apps/umbra/thread_stacks.h).
//
// The child ignores all of these but SIGQUIT. A terminal sends them to its
// whole foreground process group, the child included, and the coordinator node
// alone decides.

#include "commands/render.h"

#include <fcntl.h>
// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "command_line.h"
#include "commands/command.h"
#include "commands/join.h"
#include "commands/render_request.h"
#include "commands/run_plan.h"
#include "device_listing.h"
#include "devices.h"
#include "progress_output.h"
#include "stats_files.h"
#include "stats_report.h"
#include "stderr_relay.h"
#include "tev.h"
#include "umbra/base/bridge/mdns/socket.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/build_info.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/version.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/thread/thread_setup.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/discovery/announcer.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/tcp_transport.h"
#include "umbra/network/transport/transport.h"

namespace umbra::commands {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// Where the coordinator node listens for render nodes: its TCP sockets, and,
// with --cluster, the mDNS sockets that carry its announcement.
struct Listening {
  // The sockets the render nodes connect to
  // (include/umbra/network/transport/tcp_transport.h). Without --cluster, they
  // are on the loopback alone. With --cluster, they are on the loopback and on
  // --interface's address, or on every address.
  std::unique_ptr<network::transport::TcpListener> listener;
  // The mDNS sockets of the announcement, with --cluster.
  std::vector<base::bridge::mdns::Socket> sockets;

  // Closes every socket.
  void Close() {
    listener.reset();
    sockets.clear();
  }
};

// Opens the sockets that `options` asks the coordinator node to listen on:
// - without a cluster, the loopback alone, at a port the system chooses;
// - with a cluster, the interface's address or every address, at --port
//   or a port the system chooses;
// - with a cluster, the mDNS sockets of that interface, or of every
//   interface with multicast.
//
// Fails when no socket opens, or the port is in use.
std::expected<Listening, Error> Listen(const ClusterOptions& options) {
  Listening listening;
  network::transport::Endpoint where{
      .address = network::transport::kLoopback,
      .port = network::transport::kAnyPort,
  };
  if (options.cluster.has_value()) {
    auto sockets = base::bridge::mdns::OpenSockets(options.interface);
    if (!sockets.has_value()) {
      return std::unexpected(sockets.error());
    }
    listening.sockets = *std::move(sockets);
    // On the interface's address, or on every address (0.0.0.0).
    where.address = options.interface.has_value()
                        ? listening.sockets.front().address()
                        : network::transport::kEveryAddress;
    where.port = options.port.value_or(network::transport::kAnyPort);
  }
  auto listener = network::transport::TcpListener::Open(where, options.token);
  if (!listener.has_value()) {
    return std::unexpected(listener.error());
  }
  listening.listener = *std::move(listener);
  return listening;
}

// The two ends of the pipe that carries the stderr of the render node of
// the fork to its coordinator node.
struct StderrPipe {
  // The end that the coordinator node relays.
  int read = -1;
  // The end that becomes the render node's stderr.
  int write = -1;
};

// Opens the pipe of the render node's stderr, when the coordinator node
// draws its progress in place, on a terminal. Otherwise there is none, and
// the render node keeps the stderr it inherits. Neither end outlives an
// exec. Fails with kUnavailable when the system refuses the pipe.
std::expected<std::optional<StderrPipe>, Error> OpenStderrPipe() {
  if (!diagnostics::IsProgressDrawnInPlace()) {
    return std::nullopt;
  }
  std::array<int, 2> ends{};
  if (pipe2(ends.data(), O_CLOEXEC) != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot open the pipe of the render node's "
                          "stderr: {}",
                          std::system_category().message(errno))));
  }
  return StderrPipe{.read = ends.front(), .write = ends.back()};
}

// The render node of the fork, as its parent sees it: the child process,
// and the relay of its stderr, if the child writes through its parent.
class ForkedRenderNode {
 public:
  // Holds no child until Adopt.
  ForkedRenderNode() = default;
  ForkedRenderNode(const ForkedRenderNode&) = delete;
  ForkedRenderNode& operator=(const ForkedRenderNode&) = delete;
  ForkedRenderNode(ForkedRenderNode&&) = delete;
  ForkedRenderNode& operator=(ForkedRenderNode&&) = delete;
  // Kills the child, if it still runs, since it has no run to serve. The
  // relay then writes what the child wrote last, as it is destroyed.
  ~ForkedRenderNode() { Kill(); }

  // Takes the forked process `child` as the render node. With `pipe`, the
  // pipe of the child's stderr, it starts the relay's thread on the read
  // end. So the caller is the parent, after the fork.
  void Adopt(pid_t child, const std::optional<StderrPipe>& pipe) {
    child_ = child;
    if (pipe.has_value()) {
      // The write end is the child's alone. The pipe then ends as the
      // child ends.
      close(pipe->write);
      relay_.emplace(pipe->read);
    }
  }

  // Whether the child may still join the run. It is kGone once the child
  // has ended and is reaped. A child that ends before it joins closes no
  // connection the coordinator node holds, so the coordinator node asks here.
  [[nodiscard]] coordinator::run::Awaited JoinOutlook() {
    return HasEnded() ? coordinator::run::Awaited::kGone
                      : coordinator::run::Awaited::kMayJoin;
  }

  // Waits at most `patience` for the child to end. The child's run is over
  // and its connection closed, so the child ends by itself. Reap kills a
  // child that takes longer. Then the relay, if any, writes what the child
  // wrote last. Nothing more comes from a child that has ended.
  void Reap(std::chrono::milliseconds patience) {
    EndWithin(patience);
    if (relay_.has_value()) {
      relay_->Finish();
    }
  }

 private:
  // How often EndWithin looks at the child. waitpid has no timeout, so
  // EndWithin polls with WNOHANG. It runs once per run, and the child ends
  // within moments of its connection's close.
  static constexpr std::chrono::milliseconds kReapPoll{10};

  // Waits at most `patience` for the child to end, then kills it.
  void EndWithin(std::chrono::milliseconds patience) {
    if (child_ < 0) {
      return;
    }
    const auto deadline = std::chrono::steady_clock::now() + patience;
    while (std::chrono::steady_clock::now() < deadline) {
      if (HasEnded()) {
        return;
      }
      std::this_thread::sleep_for(kReapPoll);
    }
    UMBRA_LOG_DEBUG(kCluster,
                    "the render node of the fork took too long to "
                    "end; killed");
    Kill();
  }

  // Whether the child has ended, or there is none. Reaps an ended child
  // without waiting. An interrupted look answers no, and the next look
  // tells.
  [[nodiscard]] bool HasEnded() {
    if (child_ < 0) {
      return true;
    }
    // NOLINTNEXTLINE(misc-include-cleaner): <sys/wait.h> defines WNOHANG.
    const pid_t ended = waitpid(child_, nullptr, WNOHANG);
    if (ended == child_ || (ended < 0 && errno != EINTR)) {
      child_ = -1;
      return true;
    }
    return false;
  }

  // Kills the child, if any, and reaps it.
  void Kill() {
    if (child_ < 0) {
      return;
    }
    kill(child_, SIGKILL);
    while (waitpid(child_, nullptr, 0) < 0 && errno == EINTR) {
    }
    child_ = -1;
  }

  // The child's process id, or -1 for none.
  pid_t child_ = -1;
  // The relay of the child's stderr, when the child writes through its
  // parent.
  std::optional<diagnostics::StderrRelay> relay_;
};

// Starts the run of `plan` in its run directory, once only the frames can
// still fail. Creates the run directory, if it is missing. Returns the
// report in the run directory. The report replaces the files of the frames
// that a resumed run renders again. When the run directory cannot be
// created, StartRun reports the error and returns kExitFailure.
std::expected<umbra::StatsReport, int> StartRun(const RunPlan& plan) {
  const std::filesystem::path directory(plan.directory);
  if (auto created = coordinator::directory::CreateRunDirectory(directory);
      !created.has_value()) {
    return std::unexpected(Failure(created.error()));
  }
  return umbra::StatsReport(directory);
}

// What asks the render to stop, once its run has started: the process's
// signals. A signal handler reaches nothing but a global.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
coordinator::checkpoint::RunControl run_control;

// Whether stderr is a terminal. HandleRunSignals reads it as it installs
// the handlers, so the handler asks the system nothing.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
bool stderr_is_terminal = false;

// The line that a stop signal prints once the run stops as `stopping`
// says. The line says the run goes on stopping, and only Ctrl-\ ends umbra
// at once. When stderr is a terminal, the line first clears the progress
// line. The next redraw draws the progress line again below.
std::string_view AlreadyStopping(coordinator::checkpoint::RunStop stopping) {
  // Returns to the start of the line, and clears it with ESC [ K.
  static constexpr std::string_view kSuspending =
      "\r\x1b[Kalready suspending; Ctrl-\\ ends at once\n";
  static constexpr std::string_view kCancelling =
      "\r\x1b[Kalready cancelling; Ctrl-\\ ends at once\n";
  // The "\r\x1b[K" before the text.
  static constexpr std::size_t kClear = 4;
  const std::string_view line =
      stopping == coordinator::checkpoint::RunStop::kCancel ? kCancelling
                                                            : kSuspending;
  return stderr_is_terminal ? line : line.substr(kClear);
}

// The handler of SIGINT, SIGTERM and SIGTSTP in a render
// (RunControl::Signal). It counts SIGINT, for the coordinator node to confirm.
// SIGTERM and SIGTSTP suspend the run. A signal that arrives once the run
// stops changes nothing, and the handler says so. The handler makes only
// async-signal-safe calls: atomics, and write. It keeps errno for the
// thread it interrupts.
void RequestRunStop(int signal) {
  const int saved = errno;
  const coordinator::checkpoint::SignalTaken taken = run_control.Signal(
      signal == SIGINT ? coordinator::checkpoint::StopSignal::kInterrupt
                       : coordinator::checkpoint::StopSignal::kSuspend);
  if (taken == coordinator::checkpoint::SignalTaken::kIgnored) {
    const std::string_view line = AlreadyStopping(run_control.requested());
    // Nothing is left to do if the line cannot be written.
    [[maybe_unused]] const auto written =
        write(STDERR_FILENO, line.data(), line.size());
  }
  errno = saved;
}

// Installs RequestRunStop: SIGINT asks to cancel the render, and SIGTERM
// and SIGTSTP suspend it. SA_RESTART resumes the system calls that a signal
// interrupts. The render's threads make such calls, and do not all retry
// them. Fails with kUnavailable when the system refuses a handler.
std::expected<void, Error> HandleRunSignals() {
  stderr_is_terminal = isatty(STDERR_FILENO) == 1;
  struct sigaction action {};
  action.sa_handler = RequestRunStop;
  sigemptyset(&action.sa_mask);
  action.sa_flags = SA_RESTART;
  for (const int signal : {SIGINT, SIGTERM, SIGTSTP}) {
    if (sigaction(signal, &action, nullptr) != 0) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("cannot handle SIGINT, SIGTERM and SIGTSTP: {}",
                            std::system_category().message(errno))));
    }
  }
  return {};
}

// The checkpoints of the run whose plan is `plan`. The coordinator node writes
// one every coordinator::run::kCheckpointInterval into the run directory. The
// run resumes from those there when the plan says so.
coordinator::run::RunCheckpoints CheckpointsOf(const RunPlan& plan) {
  return {
      .interval = coordinator::run::kCheckpointInterval,
      .build = base::core::ThisBuild(),
      .start = plan.start,
  };
}

// The exit status of the run whose plan is `plan`, which ended as
// `figures` say. The coordinator node has already said how the run ended:
// - 0 when the run completed;
// - 3 when --to-pass left a frame unfinished;
// - 75 when it was suspended;
// - 130 when it was cancelled.
//
// A run that failed reports its error. A checkpoint that cannot be resumed
// (kFailedPrecondition) is a usage error. Such a checkpoint is unreadable,
// or is of a run that changed. umbra keeps it, and the error says to
// remove it with the run directory. Any other error is a failure.
int ExitOf(const RunPlan& plan,
           const std::expected<coordinator::run::RunFigures, Error>& figures) {
  if (!figures.has_value()) {
    const Error& error = figures.error();
    return error.code() == ErrorCode::kFailedPrecondition
               ? UsageError(Error(
                     ErrorCode::kInvalidArgument,
                     std::format("render: {}; umbra keeps it: {}",
                                 error.message(),
                                 coordinator::directory::RemoveToRenderAgain(
                                     plan.directory))))
               : Failure(error);
  }
  switch (figures->stopped) {
    case coordinator::checkpoint::RunStop::kSuspend:
      return kExitSuspended;
    case coordinator::checkpoint::RunStop::kCancel:
      return kExitCancelled;
    case coordinator::checkpoint::RunStop::kNone:
      break;
  }
  return figures->unfinished == base::quantity::FrameCount() ? kExitSuccess
                                                             : kExitUnfinished;
}

// Says that the run of `request` did what --to-pass asks, and how to render the
// rest, when `figures` say that it left a frame unfinished.
void LogUnfinished(
    const RenderRequest& request,
    const std::expected<coordinator::run::RunFigures, Error>& figures) {
  if (!figures.has_value() || !request.to_pass.has_value() ||
      figures->stopped != coordinator::checkpoint::RunStop::kNone ||
      figures->unfinished == base::quantity::FrameCount()) {
    return;
  }
  UMBRA_LOG_INFO(
      kCore,
      "Every frame reached pass {}, and {} of them {} passes left; "
      "running the same command without --to-pass renders the rest",
      *request.to_pass, figures->unfinished,
      figures->unfinished == base::quantity::FrameCount(1) ? "has" : "have");
}

// The coordinator node's announcement of its cluster. While it lives, it claims
// the cluster's name on the mDNS sockets of `listening`, with the
// listener's port. It is null without a cluster. Fails when another machine
// announces the cluster.
std::expected<std::unique_ptr<network::discovery::Announcer>, Error> Announce(
    const ClusterOptions& options, Listening& listening) {
  if (!options.cluster.has_value()) {
    return nullptr;
  }
  const network::discovery::Service service{
      .cluster = *options.cluster,
      .port = listening.listener->port(),
  };
  auto announcer = network::discovery::Announcer::Start(
      std::move(listening.sockets), service);
  if (!announcer.has_value()) {
    return std::unexpected(announcer.error());
  }
  UMBRA_LOG_INFO(kCluster, "Coordinating cluster '{}' from {}, port {}",
                 service.cluster, (*announcer)->host(), service.port);
  return std::move(*announcer);
}

// The callback that writes each frame's file of the run `identity` to
// `report`. Both `report` and `identity` outlive the callback. A file that
// cannot be written is logged, and the render goes on. The images matter
// more than the figures.
coordinator::run::FrameEnded FilesTo(const umbra::StatsReport& report,
                                     const umbra::RunIdentity& identity) {
  return [&report, &identity](const coordinator::run::FrameReport& frame) {
    if (auto written = report.Write(identity, frame); !written.has_value()) {
      UMBRA_LOG_ERROR(kCore, "{}", written.error().message());
    }
  };
}

// The run that `request` asks for, whose plan is `plan`. The run shows on
// `display`, if any. `report` writes its frames' files, as of the run
// `identity`. run_control asks the run to stop.
coordinator::run::RunRequest RunRequestOf(
    const RenderRequest& request, const RunPlan& plan,
    coordinator::image::Display* UMBRA_NULLABLE display,
    const umbra::StatsReport& report, const umbra::RunIdentity& identity) {
  return {
      .scene = plan.scene,
      .settings = plan.settings_path,
      .kind = request.devices.kind,
      .crop = request.crop,
      .idle_gpus = {},
      .directory = plan.directory,
      .time_codes = TimeCodesOf(plan.frames),
      .to_pass = request.to_pass,
      .display = display,
      .writing = {},
      .frame_ended = FilesTo(report, identity),
      .cluster = request.cluster.cluster.has_value()
                     ? coordinator::run::Cluster::kYes
                     : coordinator::run::Cluster::kNo,
      .own = HasOwnRenderNode(request)
                 ? coordinator::run::OwnRenderNode::kForked
                 : coordinator::run::OwnRenderNode::kNone,
      .checkpoints = CheckpointsOf(plan),
      .control = &run_control,
  };
}

// Names the command that shows the stats report of the runs of
// `request`'s scene, once the run in `directory` is over. The command
// joins every run of the scene and its settings, whatever the number of
// frames. A run that wrote no frame's file names nothing, and nor does a run
// with --crop, which umbra stats leaves out
// (include/umbra/coordinator/directory/run_directory.h).
void LogStatsCommand(const RenderRequest& request,
                     const std::filesystem::path& directory) {
  if (!request.crop.has_value() && stats::HasStatsFile(directory)) {
    UMBRA_LOG_INFO(
        kCore, "Stats: {}",
        SceneCommand("stats", request.scene, request.settings, request.root));
  }
}

// Names the commands to type after the run of `request` in `directory`, which
// ended with `figures`: the one that shows its report, and the one that renders
// the frames left unfinished.
void LogNextCommands(
    const RenderRequest& request, const std::filesystem::path& directory,
    const std::expected<coordinator::run::RunFigures, Error>& figures) {
  LogStatsCommand(request, directory);
  LogUnfinished(request, figures);
}

// The devices of the render node of the fork, and the GPUs that it leaves idle.
struct OwnDevices {
  // The machine's hardware. None without a render node of the fork, for which
  // nothing looks at the machine.
  std::optional<devices::Hardware> hardware;
  // The devices of the render node of the fork.
  std::vector<devices::RenderDevice> chosen;
  // The names of the machine's usable GPUs, when those devices are CPUs.
  std::vector<std::string> idle_gpus;
};

// The names of the usable GPUs of `hardware` that a render on devices of `kind`
// leaves idle. A render on GPUs leaves none that this names.
std::vector<std::string> IdleGpusOf(devices::DeviceKind kind,
                                    const devices::Hardware& hardware) {
  std::vector<std::string> idle;
  if (kind == devices::DeviceKind::kGpu) {
    return idle;
  }
  for (devices::RenderDevice& device : devices::RenderDevices(hardware)) {
    if (device.kind() == devices::DeviceKind::kGpu) {
      idle.push_back(std::move(device.name));
    }
  }
  return idle;
}

// Finds the devices of the render node of the fork, if `request` has one, on
// the machine's hardware. The render node reads the hardware too. So a
// --devices that names no device of the machine is a usage error here.
// Otherwise the coordinator node would wait for a render node that never
// joins. A render on CPUs looks for GPUs here all the same, to say at its end
// that they were idle. Its render node does not. Fails with kInvalidArgument
// for such a --devices, or as reading the hardware does.
std::expected<OwnDevices, Error> FindOwnDevices(const RenderRequest& request) {
  OwnDevices own;
  if (!HasOwnRenderNode(request)) {
    return own;
  }
  auto hardware = devices::ReadHardware();
  if (!hardware.has_value()) {
    return std::unexpected(hardware.error());
  }
  auto chosen = devices::ResolveDevices(request.devices, *hardware);
  if (!chosen.has_value()) {
    return std::unexpected(chosen.error());
  }
  own.idle_gpus = IdleGpusOf(request.devices.kind, *hardware);
  own.chosen = *std::move(chosen);
  own.hardware = *std::move(hardware);
  return own;
}

// Shows umbra's version and build on stderr, and the devices `own` of the
// render node of the fork, unless `global` has -q.
void ShowDevices(const cli::ParsedCommand& global, const OwnDevices& own) {
  if (global.Count("quiet") > 0) {
    return;
  }
  const base::core::BuildInfo build = base::core::GetBuildInfo();
  std::print(stderr, "umbra version {} ({}, {})\n{}", base::core::Version(),
             build.build_type, build.arch,
             own.hardware.has_value()
                 ? devices::FormatRenderDevices(*own.hardware, own.chosen)
                 : std::string());
}

// Coordinates the render of `request` with the render nodes that connect
// to `listening`, once the libraries are initialized. It plans the run,
// announces the cluster, if any, and starts the run. The coordinator node
// renders the run, and writes each frame's file of the report. Then the
// command that shows the report is named. The run fails when `child`, the
// render node of the fork, ends before it joins. Returns umbra's exit
// status. `idle_gpus` names the GPUs of the machine that the render leaves
// idle.
int CoordinateRender(const RenderRequest& request, Listening& listening,
                     ForkedRenderNode& child,
                     std::vector<std::string> idle_gpus) {
  const auto plan = PlanRun(request);
  if (!plan.has_value()) {
    return plan.error();
  }
  // The announcer withdraws the name as the render returns, in any case.
  const auto announcer = Announce(request.cluster, listening);
  if (!announcer.has_value()) {
    return Failure(announcer.error());
  }
  // The display outlives the run, which holds a pointer to the display.
  std::optional<umbra::TevDisplay> display;
  if (request.display.has_value()) {
    display.emplace(*request.display);
  }
  auto report = StartRun(*plan);
  if (!report.has_value()) {
    return report.error();
  }
  if (auto handled = HandleRunSignals(); !handled.has_value()) {
    return Failure(handled.error());
  }
  const umbra::RunIdentity identity{
      .build = base::core::ThisBuild(),
      .build_type = std::string(base::core::GetBuildInfo().build_type),
      .scene = std::string(request.scene),
      .settings = plan->settings_path,
  };
  coordinator::run::RunRequest run =
      RunRequestOf(request, *plan, display.has_value() ? &*display : nullptr,
                   *report, identity);
  run.idle_gpus = std::move(idle_gpus);
  if (HasOwnRenderNode(request)) {
    // The render node of the fork outlives the run. It counts as gone once
    // it ends.
    run.awaited = [&child] { return child.JoinOutlook(); };
  }
  const auto figures = coordinator::run::Coordinate(*listening.listener, run);
  LogNextCommands(request, plan->directory, figures);
  return ExitOf(*plan, figures);
}

// Runs the render node of `request` in the child of the fork, for the
// coordinator node that listens on `listening`. The child closes what is
// its parent's: the listening sockets, and the read end of `pipe`, if any.
// The write end becomes its stderr. Returns the child's exit status, once
// its run is over.
int ServeAsForkedChild(const RenderRequest& request, Listening& listening,
                       const std::optional<StderrPipe>& pipe) {
  const network::transport::Endpoint coordinator_node{
      .address = network::transport::kLoopback,
      .port = listening.listener->port(),
  };
  // The coordinator node's sockets belong to the coordinator node, so the child
  // closes its copies.
  listening.Close();
  std::optional<int> relayed_stderr;
  if (pipe.has_value()) {
    // A read end left open would keep the pipe readable once the parent is
    // gone. A write would then wait for a reader that never reads.
    close(pipe->read);
    relayed_stderr = pipe->write;
  }
  return ServeForkedRenderNode(request.devices, coordinator_node,
                               request.cluster.token, relayed_stderr);
}

// Forks the render node of `request`, unless it has none of its own, for the
// coordinator node that listens on `listening`. The pipe of the child's
// stderr, if any, opens before the fork (OpenStderrPipe). In the parent,
// `child` holds the render node, and the result is none. In the child, the
// result is the child's exit status, once its run is over. Fails when the
// system refuses the pipe or the fork.
std::expected<std::optional<int>, Error> ForkRenderNode(
    const RenderRequest& request, Listening& listening,
    ForkedRenderNode& child) {
  if (!HasOwnRenderNode(request)) {
    return std::nullopt;
  }
  const auto pipe = OpenStderrPipe();
  if (!pipe.has_value()) {
    return std::unexpected(pipe.error());
  }
  const pid_t forked = fork();
  if (forked < 0) {
    Error refused(ErrorCode::kUnavailable,
                  std::format("cannot fork the render node: {}",
                              std::system_category().message(errno)));
    if (pipe->has_value()) {
      close((*pipe)->read);
      close((*pipe)->write);
    }
    return std::unexpected(std::move(refused));
  }
  if (forked > 0) {
    child.Adopt(forked, *pipe);
    return std::nullopt;
  }
  return ServeAsForkedChild(request, listening, *pipe);
}

// Renders `request`, whose options are read. `global` holds umbra's
// global options. RenderOn listens, forks the render node, initializes
// the libraries and coordinates the run. Then it reaps the render node,
// and writes what that one wrote last through it.
// Returns umbra's exit status. In the child of the fork, it returns the
// child's own exit status.
int RenderOn(const cli::ParsedCommand& global, const RenderRequest& request) {
  WarnOpenCluster(request.cluster, ClusterEnd::kCoordinatorNode);
  auto listening = Listen(request.cluster);
  if (!listening.has_value()) {
    return Failure(listening.error());
  }
  ForkedRenderNode child;
  const auto forked = ForkRenderNode(request, *listening, child);
  if (!forked.has_value()) {
    return Failure(forked.error());
  }
  if (forked->has_value()) {
    return **forked;
  }
  base::thread::ConfigureThreadPoolWorkers();
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  auto own = FindOwnDevices(request);
  if (!own.has_value()) {
    return UsageError(own.error());
  }
  ShowDevices(global, *own);
  const int status =
      CoordinateRender(request, *listening, child, std::move(own->idle_gpus));
  // The run is over and its connections are closed. The render node of
  // the fork ends once it sees that. The sockets close first, so a child
  // that is still starting finds no coordinator node.
  listening->Close();
  child.Reap(std::chrono::duration_cast<std::chrono::milliseconds>(
      2 * network::protocol::kSilence));
  return status;
}

}  // namespace

int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render) {
  // Render checks the options before it starts anything, so a usage error
  // costs nothing.
  const auto request = ParseRender(render);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (render.Count("dry-run") > 0) {
    return DryRun(*request);
  }
  return RenderOn(global, *request);
}

}  // namespace umbra::commands
