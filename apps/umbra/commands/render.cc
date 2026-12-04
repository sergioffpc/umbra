// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra render` plans, starts, coordinates and ends its run. See
// apps/umbra/commands/render.h for its steps.
//
// The fork comes first, before anything starts a thread: a child of a
// process with threads may call only async-signal-safe functions until it
// execs (POSIX, fork(2)), since a lock another thread held at the fork stays
// held in the child, forever. oneTBB, OpenUSD and CUDA all start threads
// and take locks as they initialize, so the parent reads its command line
// and opens its listening sockets, which start none, forks, and only then
// does either process start oneTBB or touch a library: each initializes its
// own. The child calls `umbra render-node`'s entry point
// (apps/umbra/commands/render_node.h) without exec, the arguments already
// read, its listening sockets closed.
//
// The stop signals reach the run through one global, run_control, since a
// signal handler reaches nothing but a global: the first SIGINT asks the
// run to cancel, and the first SIGTERM or SIGTSTP to suspend; a second
// signal, while the run stops, ends umbra at once. The child ignores them
// all: a terminal sends them to its whole foreground process group, and the
// coordinator alone decides.

#include "commands/render.h"

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <limits>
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
#include "commands/render_node.h"
#include "device_listing.h"
#include "devices.h"
#include "frames.h"
#include "intervals.h"
#include "stats_report.h"
#include "tev.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/build_info.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/core/version.h"
#include "umbra/delegate/session.h"
#include "umbra/discovery/announcer.h"
#include "umbra/ext/mdns/socket.h"
#include "umbra/remote/liveness.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/display.h"
#include "umbra/resume/run_directory.h"

namespace umbra::commands {
namespace {

using core::Error;
using core::ErrorCode;
using resume::kDefaultRoot;
using resume::Overwrite;

// Whether a render writes the report of --stats.
enum class Report : std::uint8_t {
  // No report file is opened or written.
  kNone,
  // stats.<frame>.json in the run directory, one per frame.
  kStats,
};

// What `umbra render` renders: its scene, how to load it, its frames, the
// devices of its render node, and the display it shows them on.
struct RenderRequest {
  // The path of the USD file to render, as given; viewing argv.
  std::string_view scene;
  // The RenderSettings prim of --settings, or empty for the stage's.
  std::string settings;
  // The frames of --frames, or none for the stage's.
  std::optional<umbra::FrameRange> frames;
  // The time codes between two frames, of --step: above 0.
  double step = 1.0;
  // The devices of --devices, for its render node, or empty for all of
  // them; "none" for no render node of its own.
  std::string_view devices;
  // The tev of --display, if any.
  std::optional<umbra::TevAddress> display;
  // The root of the run directories, of --root, or kDefaultRoot; viewing
  // argv or static.
  std::string_view root = kDefaultRoot;
  // Whether --overwrite empties the run directory first.
  Overwrite overwrite = Overwrite::kNo;
  // Whether --resume continues the run of the run directory.
  coordinator::RunStart start = coordinator::RunStart::kNew;
  // Whether --stats asks for the report.
  Report report = Report::kNone;
  // How often it writes its checkpoint, of --checkpoint-interval; none for
  // --no-checkpoint.
  std::optional<std::chrono::seconds> checkpoint_interval =
      umbra::kDefaultCheckpointInterval;
  // T for its render nodes, of --film-interval.
  umbra::FilmIntervals film_intervals;
  // The cluster it coordinates, if any.
  ClusterOptions cluster;
};

// Whether `request` forks a render node of its own: unless --devices=none.
bool HasOwnRenderNode(const RenderRequest& request) {
  return request.devices != "none";
}

// The tev of `render`'s --display, if it has one.
std::expected<std::optional<umbra::TevAddress>, Error> DisplayOf(
    const cli::ParsedCommand& render) {
  if (render.Count("display") == 0) {
    return std::nullopt;
  }
  return umbra::ParseDisplay(render.Value("display"));
}

// Reads `render`'s --frames and --step into `request`. Fails when either is
// malformed, or they give more frames than one process renders.
std::expected<void, Error> ParseFrameOptions(const cli::ParsedCommand& render,
                                             RenderRequest& request) {
  if (render.Count("frames") > 0) {
    const auto frames = umbra::ParseFrames(render.Value("frames"));
    if (!frames.has_value()) {
      return std::unexpected(frames.error());
    }
    request.frames = *frames;
  }
  if (render.Count("step") > 0) {
    const auto step = umbra::ParseStep(render.Value("step"));
    if (!step.has_value()) {
      return std::unexpected(step.error());
    }
    request.step = *step;
  }
  // A requested range is checked now, so that too many frames is a usage
  // error; the stage's range is known only once the scene is open.
  if (!request.frames.has_value()) {
    return {};
  }
  return umbra::Frames::Of(*request.frames, request.step)
      .transform([](const umbra::Frames&) {});
}

// Reads `render`'s --resume into `request`. Fails when it is given with
// --overwrite.
std::expected<void, Error> ParseResume(const cli::ParsedCommand& render,
                                       RenderRequest& request) {
  if (render.Count("resume") == 0) {
    return {};
  }
  if (request.overwrite == Overwrite::kYes) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "render: --resume continues the run of the "
                                 "run directory, which --overwrite deletes; "
                                 "give one of them"));
  }
  request.start = coordinator::RunStart::kResume;
  return {};
}

// Checks `request`'s run directory root, and reads `render`'s --resume,
// --no-checkpoint and --checkpoint-interval into it. Fails when the root is
// empty, --resume is given with --overwrite, or the interval is malformed or
// given with --no-checkpoint.
std::expected<void, Error> ParseRunOptions(const cli::ParsedCommand& render,
                                           RenderRequest& request) {
  if (request.root.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "render: --root needs a directory"));
  }
  if (auto resumed = ParseResume(render, request); !resumed.has_value()) {
    return resumed;
  }
  const bool interval = render.Count("checkpoint-interval") > 0;
  if (render.Count("no-checkpoint") > 0) {
    if (interval) {
      return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                   "render: --checkpoint-interval needs a "
                                   "checkpoint, which --no-checkpoint "
                                   "turns off"));
    }
    request.checkpoint_interval = std::nullopt;
    return {};
  }
  if (!interval) {
    return {};
  }
  const auto parsed = umbra::ParseInterval(render.Value("checkpoint-interval"));
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  request.checkpoint_interval = *parsed;
  return {};
}

// Reads `render`'s --film-interval into `request`, and checks its
// --devices against its --cluster: without devices of its own, the
// coordinator renders only with the render nodes that join it, which need
// a cluster to find it. Fails when the intervals are malformed, or
// --devices=none comes without --cluster.
std::expected<void, Error> ParseRenderNodeOptions(
    const cli::ParsedCommand& render, RenderRequest& request) {
  if (render.Count("film-interval") > 0) {
    const auto intervals =
        umbra::ParseFilmIntervals(render.Value("film-interval"));
    if (!intervals.has_value()) {
      return std::unexpected(intervals.error());
    }
    request.film_intervals = *intervals;
  }
  if (!HasOwnRenderNode(request) && !request.cluster.cluster.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              "render: --devices=none needs --cluster: without devices of "
              "its own, the coordinator renders only with render nodes that "
              "join it"));
  }
  return {};
}

// The scene and options of `umbra render`: exactly one scene.
std::expected<RenderRequest, Error> ParseRender(
    const cli::ParsedCommand& render) {
  const auto scene = SceneOf(render);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  auto display = DisplayOf(render);
  if (!display.has_value()) {
    return std::unexpected(display.error());
  }
  const auto cluster = ParseClusterOptions(render);
  if (!cluster.has_value()) {
    return std::unexpected(cluster.error());
  }
  RenderRequest request{
      .scene = *scene,
      .settings = std::string(render.Value("settings")),
      .frames = std::nullopt,
      .step = 1.0,
      .devices = render.Value("devices"),
      .display = std::move(*display),
      .root = render.Count("root") > 0 ? render.Value("root") : kDefaultRoot,
      .overwrite =
          render.Count("overwrite") > 0 ? Overwrite::kYes : Overwrite::kNo,
      .start = coordinator::RunStart::kNew,
      .report = render.Count("stats") > 0 ? Report::kStats : Report::kNone,
      .checkpoint_interval = umbra::kDefaultCheckpointInterval,
      .film_intervals = {},
      .cluster = *cluster,
  };
  const auto parsed =
      ParseRunOptions(render, request)
          .and_then([&] { return ParseFrameOptions(render, request); })
          .and_then([&] { return ParseRenderNodeOptions(render, request); });
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  return request;
}

// Where the coordinator listens for render nodes: its TCP sockets, and,
// with --cluster, the mDNS sockets its announcement goes out on.
struct Listening {
  // The sockets the render nodes connect to: on the loopback alone without
  // --cluster; with it, on --interface's address, or every address, and
  // on the loopback too (include/umbra/cluster/tcp_transport.h).
  std::unique_ptr<cluster::TcpListener> listener;
  // The mDNS sockets of the announcement, with --cluster.
  std::vector<ext::mdns::Socket> sockets;

  // Closes every socket.
  void Close() {
    listener.reset();
    sockets.clear();
  }
};

// Opens the sockets `options` asks the coordinator to listen on: without
// a cluster, the loopback alone, at a port the system chooses; with one,
// its interface's address, or every address, at --port or one the system
// chooses, and the mDNS sockets of that interface, or of every interface
// with multicast. Fails when no socket opens or the port is in use.
std::expected<Listening, Error> Listen(const ClusterOptions& options) {
  Listening listening;
  cluster::Endpoint where{.address = cluster::kLoopback, .port = 0};
  if (options.cluster.has_value()) {
    auto sockets = ext::mdns::OpenSockets(options.interface);
    if (!sockets.has_value()) {
      return std::unexpected(sockets.error());
    }
    listening.sockets = *std::move(sockets);
    // On the interface's address, or on every address (0.0.0.0).
    where.address = options.interface.has_value()
                        ? listening.sockets.front().address().octets
                        : cluster::Endpoint().address;
    where.port = options.port.value_or(0);
  }
  auto listener = cluster::TcpListener::Open(where, cluster::kProtocolVersion,
                                             options.token);
  if (!listener.has_value()) {
    return std::unexpected(listener.error());
  }
  listening.listener = *std::move(listener);
  return listening;
}

// The render node of the fork, as its parent sees it.
class ForkedRenderNode {
 public:
  // None, until Adopt.
  ForkedRenderNode() = default;
  ForkedRenderNode(const ForkedRenderNode&) = delete;
  ForkedRenderNode& operator=(const ForkedRenderNode&) = delete;
  ForkedRenderNode(ForkedRenderNode&&) = delete;
  ForkedRenderNode& operator=(ForkedRenderNode&&) = delete;
  // Ends the child, if it still runs: it has no run to serve.
  ~ForkedRenderNode() { Kill(); }

  // Becomes the child of process id `child`, forked.
  void Adopt(pid_t child) { child_ = child; }

  // Waits for the child to end, at most `patience`: its run is over, and
  // its connection closed, so it ends by itself; one that takes longer is
  // killed.
  void Reap(std::chrono::milliseconds patience) {
    if (child_ < 0) {
      return;
    }
    const auto deadline = std::chrono::steady_clock::now() + patience;
    while (std::chrono::steady_clock::now() < deadline) {
      const pid_t ended = waitpid(child_, nullptr, WNOHANG);
      if (ended == child_ || (ended < 0 && errno != EINTR)) {
        child_ = -1;
        return;
      }
      std::this_thread::sleep_for(kReapPoll);
    }
    UMBRA_LOG_DEBUG(kCluster,
                    "the render node of the fork took too long to "
                    "end; killed");
    Kill();
  }

 private:
  // How often Reap looks at the child: waitpid has no timeout, so Reap
  // polls it with WNOHANG, once per run, as the child ends on its own
  // within moments of its connection's close.
  static constexpr std::chrono::milliseconds kReapPoll{10};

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

  // The child's process id; -1 for none.
  pid_t child_ = -1;
};

// What a render's checkpoint and report say of umbra.
struct BuildIdentity {
  // Its version ("0.1.0").
  std::string version;
  // The commit it was built from, abbreviated; empty when unknown.
  std::string commit;
};

// This build of umbra, as the checkpoint and the report say it.
BuildIdentity ThisBuildIdentity() {
  return {
      .version = std::string(core::Version()),
      .commit = ShortCommit(core::GetBuildInfo().commit),
  };
}

// What a run does, as its plan decides before it starts: its run directory
// and its frames.
struct RunPlan {
  // The run directory, which the products' relative files resolve against.
  std::string directory;
  // The frames it renders.
  umbra::Frames frames;
  // The path of its render settings prim.
  std::string settings_path;
};

// The plan of `request`: reads the scene's render settings, its products'
// names and its time codes from its layers, works out its frames, and
// checks its run directory, which it leaves as it is: StartRun prepares
// it. Reports its error and gives its exit code when it fails: a usage
// error when it renders several frames and a product's name has no frame
// token, its run directory holds files and neither --overwrite nor --resume
// is given, or --resume finds no checkpoint there; a failure when the scene
// cannot be read, its frames are invalid, or the run directory cannot be
// used.
std::expected<RunPlan, int> PlanRun(const RenderRequest& request) {
  const auto read = delegate::ReadRenderPlan(request.scene, request.settings);
  if (!read.has_value()) {
    return std::unexpected(Failure(read.error()));
  }
  auto frames = umbra::FramesOf(request.frames, read->time_codes, request.step);
  if (!frames.has_value()) {
    return std::unexpected(Failure(frames.error()));
  }
  if (auto checked = resume::CheckFrameTokens(read->products, frames->count());
      !checked.has_value()) {
    return std::unexpected(UsageError(checked.error()));
  }
  const std::optional<umbra::FrameRange> range = frames->range();
  const std::filesystem::path directory =
      resume::RunDirectory(request.root, request.scene, read->settings,
                           range.has_value() ? std::optional(resume::RunFrames{
                                                   .first = range->start,
                                                   .last = range->end,
                                                   .step = frames->step(),
                                               })
                                             : std::nullopt);
  if (auto checked =
          request.start == coordinator::RunStart::kResume
              ? resume::CheckResumable(directory)
              : resume::CheckRunDirectory(directory, request.overwrite);
      !checked.has_value()) {
    return std::unexpected(checked.error().code() == ErrorCode::kInvalidArgument
                               ? UsageError(checked.error())
                               : Failure(checked.error()));
  }
  return RunPlan{
      .directory = directory.string(),
      .frames = *frames,
      .settings_path = read->settings_path,
  };
}

// Starts the run of `plan`, as `request` asks, in its run directory, once
// nothing but its frames is left to fail: for a new run, creates the
// directory, or empties it for --overwrite. Reports its error and gives its
// exit code when it fails: a usage error when the directory has gained
// files since the plan checked it, without --overwrite; a failure when it
// cannot be used. Gives the report of --stats in it, or none without
// --stats; a resumed run's report replaces the files of the frames it
// renders again.
std::expected<std::optional<umbra::StatsReport>, int> StartRun(
    const RunPlan& plan, const RenderRequest& request) {
  const std::filesystem::path directory(plan.directory);
  if (auto prepared =
          request.start == coordinator::RunStart::kResume
              ? std::expected<void, Error>()
              : resume::PrepareRunDirectory(directory, request.overwrite);
      !prepared.has_value()) {
    return std::unexpected(prepared.error().code() ==
                                   ErrorCode::kInvalidArgument
                               ? UsageError(prepared.error())
                               : Failure(prepared.error()));
  }
  if (request.report == Report::kNone) {
    return std::nullopt;
  }
  return std::optional(umbra::StatsReport(directory));
}

// What asks the render to stop: the signals of the process, once its run
// has started. A signal handler reaches nothing but a global.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
render::RunControl run_control;

// The handler of SIGINT, SIGTERM and SIGTSTP in a render: the first asks
// the run to cancel, for SIGINT, or to suspend; a second, while the run
// stops, ends umbra at once, as a failure, leaving the last periodic
// checkpoint. Only async-signal-safe calls: an atomic, and _exit.
extern "C" void RequestRunStop(int signal) {
  if (run_control.requested() != render::RunStop::kNone) {
    _exit(kExitFailure);
  }
  run_control.Request(signal == SIGINT ? render::RunStop::kCancel
                                       : render::RunStop::kSuspend);
}

// Has SIGINT cancel the render, and SIGTERM and SIGTSTP suspend it, as
// RequestRunStop does. SA_RESTART resumes the system calls a signal
// interrupts, which the render's threads make and do not all retry. Fails
// with kUnavailable when the system refuses a handler.
std::expected<void, Error> HandleRunSignals() {
  struct sigaction action{};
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

// The checkpoints of a run of `request`, whose plan is `plan`: written
// every interval of --checkpoint-interval to `checkpoint` in the run
// directory, and resumed from with --resume; none with --no-checkpoint,
// unless --resume, which reads the checkpoint and then writes it only as
// the run suspends or loses its last render node.
std::optional<coordinator::RunCheckpoints> CheckpointsOf(
    const RenderRequest& request, const RunPlan& plan) {
  if (!request.checkpoint_interval.has_value() &&
      request.start == coordinator::RunStart::kNew) {
    return std::nullopt;
  }
  BuildIdentity build = ThisBuildIdentity();
  return coordinator::RunCheckpoints{
      .path = (std::filesystem::path(plan.directory) / resume::kCheckpointFile)
                  .string(),
      .interval =
          request.checkpoint_interval.has_value()
              ? std::chrono::duration<double>(*request.checkpoint_interval)
              : std::chrono::duration<double>(
                    std::numeric_limits<double>::infinity()),
      .version = std::move(build.version),
      .commit = std::move(build.commit),
      .start = request.start,
  };
}

// The exit status of a run that ended as `figures` say: 0 when it
// completed, 75 when it was suspended and 130 when it was cancelled, the
// coordinator having said which; or of one that failed with its error, a
// usage error for a checkpoint that cannot be resumed.
int ExitOf(const std::expected<coordinator::RunFigures, Error>& figures) {
  if (!figures.has_value()) {
    const Error& error = figures.error();
    return error.code() == ErrorCode::kInvalidArgument &&
                   error.message().contains("cannot be resumed")
               ? UsageError(Error(
                     ErrorCode::kInvalidArgument,
                     std::format("render: --resume: {}; render it anew with "
                                 "--overwrite",
                                 error.message())))
               : Failure(error);
  }
  switch (figures->stopped) {
    case render::RunStop::kSuspend:
      return kExitSuspended;
    case render::RunStop::kCancel:
      return kExitCancelled;
    case render::RunStop::kNone:
      break;
  }
  return kExitSuccess;
}

// The coordinator's announcement of its cluster: claims the cluster's name,
// on the mDNS sockets of `listening`, with its listener's port, while it
// lives. None without a cluster. Fails when another machine announces the
// cluster.
std::expected<std::unique_ptr<discovery::Announcer>, Error> Announce(
    const ClusterOptions& options, Listening& listening) {
  if (!options.cluster.has_value()) {
    return nullptr;
  }
  const discovery::Service service{
      .cluster = *options.cluster,
      .port = listening.listener->port(),
      .protocol = cluster::kProtocolVersion,
  };
  auto announcer =
      discovery::Announcer::Start(std::move(listening.sockets), service);
  if (!announcer.has_value()) {
    return std::unexpected(announcer.error());
  }
  UMBRA_LOG_INFO(kCluster, "Coordinating cluster '{}' from {}, port {}",
                 service.cluster, (*announcer)->host(), service.port);
  return std::move(*announcer);
}

// The time code of each frame of `plan`, in their order.
std::vector<std::optional<double>> TimeCodesOf(const RunPlan& plan) {
  std::vector<std::optional<double>> frames;
  frames.reserve(plan.frames.count());
  for (std::uint64_t index = 0; index < plan.frames.count(); ++index) {
    frames.push_back(plan.frames.At(index));
  }
  return frames;
}

// What writes each frame's file of the run `identity` to `report`, which
// outlives it with `identity`; nothing without a report. A file that
// cannot be written is said, and the render goes on: its images matter
// more than its figures.
coordinator::FrameEnded FilesTo(const umbra::StatsReport* UMBRA_NULLABLE report,
                                const umbra::RunIdentity& identity) {
  if (report == nullptr) {
    return {};
  }
  return [report, &identity](const coordinator::FrameReport& frame) {
    if (auto written = report->Write(identity, frame); !written.has_value()) {
      UMBRA_LOG_ERROR(kCore, "{}", written.error().message());
    }
  };
}

// The run `request` asks for, whose plan is `plan`, on `display`, if any,
// its frames' files written by `report`, if any, as of the run `identity`,
// its stop asked by run_control.
coordinator::RunRequest RunRequestOf(
    const RenderRequest& request, const RunPlan& plan,
    render::Display* UMBRA_NULLABLE display,
    const umbra::StatsReport* UMBRA_NULLABLE report,
    const umbra::RunIdentity& identity) {
  return {
      .scene =
          std::filesystem::absolute(request.scene).lexically_normal().string(),
      .settings = request.settings,
      .directory = plan.directory,
      .frames = TimeCodesOf(plan),
      .film_interval = request.film_intervals.loopback,
      .network_film_interval = request.film_intervals.network,
      .display = display,
      .writing = {},
      .frame_ended = FilesTo(report, identity),
      .cluster = request.cluster.cluster.has_value()
                     ? coordinator::Cluster::kYes
                     : coordinator::Cluster::kNo,
      .checkpoints = CheckpointsOf(request, plan),
      .control = &run_control,
  };
}

// Shows umbra's version and build on stderr, and the devices of the render
// node of the fork, unless `global` has -q; reads the hardware for them,
// which the render node reads too, so that a --devices that names no
// device is a usage error here, which the coordinator would otherwise wait
// on forever for a render node that never joins. Fails with
// kInvalidArgument for such a --devices, or as reading the hardware does.
std::expected<void, Error> ShowDevices(const cli::ParsedCommand& global,
                                       const RenderRequest& request) {
  std::vector<devices::RenderDevice> chosen;
  std::optional<devices::Hardware> hardware;
  if (HasOwnRenderNode(request)) {
    auto read = devices::ReadHardware();
    if (!read.has_value()) {
      return std::unexpected(read.error());
    }
    hardware = *std::move(read);
    auto resolved = devices::ResolveDevices(request.devices,
                                            devices::RenderDevices(*hardware));
    if (!resolved.has_value()) {
      return std::unexpected(resolved.error());
    }
    chosen = *std::move(resolved);
  }
  if (global.Count("quiet") > 0) {
    return {};
  }
  const core::BuildInfo build = core::GetBuildInfo();
  std::print(stderr, "umbra version {} ({}, {})\n{}", core::Version(),
             build.build_type, build.arch,
             hardware.has_value()
                 ? devices::FormatRenderDevices(*hardware, chosen)
                 : std::string());
  return {};
}

// Coordinates the render of `request` with the render nodes that connect
// to `listening`, once the libraries are initialized: plans the run,
// announces its cluster, if any, starts the run, renders it with the
// coordinator, and writes each frame's file of its report, if any. Gives
// umbra's exit status.
int CoordinateRender(const RenderRequest& request, Listening& listening) {
  const auto plan = PlanRun(request);
  if (!plan.has_value()) {
    return plan.error();
  }
  // Withdrawn when the render returns, whether it succeeded or not.
  const auto announcer = Announce(request.cluster, listening);
  if (!announcer.has_value()) {
    return Failure(announcer.error());
  }
  // The display outlives the run, which holds a pointer to it.
  std::optional<umbra::TevDisplay> display;
  if (request.display.has_value()) {
    display.emplace(*request.display);
  }
  auto report = StartRun(*plan, request);
  if (!report.has_value()) {
    return report.error();
  }
  if (auto handled = HandleRunSignals(); !handled.has_value()) {
    return Failure(handled.error());
  }
  BuildIdentity build = ThisBuildIdentity();
  const umbra::RunIdentity identity{
      .umbra = std::move(build.version),
      .commit = std::move(build.commit),
      .scene = std::string(request.scene),
      .settings = plan->settings_path,
  };
  const coordinator::RunRequest run =
      RunRequestOf(request, *plan, display.has_value() ? &*display : nullptr,
                   report->has_value() ? &**report : nullptr, identity);
  return ExitOf(coordinator::Coordinate(*listening.listener, run));
}

// Forks the render node of `request`, unless --devices=none, for the
// coordinator listening on `listening`; `child` holds it in the parent.
// Gives, in the child, its exit status, once its run is over; none in the
// parent. Fails when the system refuses the fork.
std::expected<std::optional<int>, Error> ForkRenderNode(
    const RenderRequest& request, Listening& listening,
    ForkedRenderNode& child) {
  if (!HasOwnRenderNode(request)) {
    return std::nullopt;
  }
  const pid_t forked = fork();
  if (forked < 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot fork the render node: {}",
                          std::system_category().message(errno))));
  }
  if (forked > 0) {
    child.Adopt(forked);
    return std::nullopt;
  }
  const cluster::Endpoint coordinator{
      .address = cluster::kLoopback,
      .port = listening.listener->port(),
  };
  // The coordinator's sockets are its own: the child closes its copies.
  listening.Close();
  return ServeForkedRenderNode(request.devices, coordinator,
                               request.cluster.token);
}

}  // namespace

int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render) {
  // The render's options are checked before anything is started, so that
  // a usage error costs nothing.
  const auto request = ParseRender(render);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  WarnOpenCluster(request->cluster, ClusterEnd::kCoordinator);
  auto listening = Listen(request->cluster);
  if (!listening.has_value()) {
    return Failure(listening.error());
  }
  ForkedRenderNode child;
  const auto forked = ForkRenderNode(*request, *listening, child);
  if (!forked.has_value()) {
    return Failure(forked.error());
  }
  if (forked->has_value()) {
    return **forked;
  }
  core::NameThreadPoolWorkers();
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  if (auto shown = ShowDevices(global, *request); !shown.has_value()) {
    return UsageError(shown.error());
  }
  const int status = CoordinateRender(*request, *listening);
  // The run is over: its connections are closed, and the render node of
  // the fork ends once it sees it; the sockets close first, so that a
  // child still starting finds no coordinator.
  listening->Close();
  child.Reap(std::chrono::duration_cast<std::chrono::milliseconds>(
      2 * remote::kSilence));
  return status;
}

}  // namespace umbra::commands
