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
// own. The child calls `umbra join`'s entry point
// (apps/umbra/commands/join.h) without exec, the arguments already
// read, its listening sockets closed.
//
// The stop signals reach the run through one global, run_control, since a
// signal handler reaches nothing but a global: SIGINT is counted, and the
// coordinator cancels the run once a second follows the first within 5 s
// (include/umbra/coordinator/cancel_confirmation.h); SIGTERM and SIGTSTP
// ask it to suspend. Once the run stops, suspending or cancelling, a
// signal changes nothing: the handler says so on stderr itself, with
// write(2), which is async-signal-safe, and names Ctrl-\ (SIGQUIT), the one
// key that ends umbra at once (apps/umbra/thread_stacks.h). The child
// ignores them all: a terminal sends them to its whole foreground process
// group, and the coordinator alone decides.

#include "commands/render.h"

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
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
#include "device_listing.h"
#include "devices.h"
#include "frames.h"
#include "stats_report.h"
#include "tev.h"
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
#include "umbra/ext/json/json.h"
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
  // The devices of --devices, for its render node, "all" or empty for all
  // of them; "none" for no render node of its own.
  std::string_view devices;
  // The tev of --display, if any.
  std::optional<umbra::TevAddress> display;
  // The root of the run directories, of --root, or kDefaultRoot; viewing
  // argv or static.
  std::string_view root = kDefaultRoot;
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

// Checks `request`'s run directory root. Fails when it is empty.
std::expected<void, Error> CheckRoot(const RenderRequest& request) {
  if (request.root.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "render: --root needs a directory"));
  }
  return {};
}

// Checks `request`'s --devices against its --cluster: without devices of
// its own, the coordinator renders only with the render nodes that join
// it, which need a cluster to find it. Fails when --devices=none comes
// without --cluster.
std::expected<void, Error> ParseRenderNodeOptions(
    const RenderRequest& request) {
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
      .cluster = *cluster,
  };
  const auto parsed =
      CheckRoot(request)
          .and_then([&] { return ParseFrameOptions(render, request); })
          .and_then([&] { return ParseRenderNodeOptions(request); });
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
  auto listener = cluster::TcpListener::Open(where, options.token);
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

  // Whether the child may still join the run: kGone once it has ended,
  // reaped then. A child that ends before it joins closes no connection
  // the coordinator holds, so the coordinator asks.
  [[nodiscard]] coordinator::Awaited JoinOutlook() {
    return HasEnded() ? coordinator::Awaited::kGone
                      : coordinator::Awaited::kMayJoin;
  }

  // Waits for the child to end, at most `patience`: its run is over, and
  // its connection closed, so it ends by itself; one that takes longer is
  // killed.
  void Reap(std::chrono::milliseconds patience) {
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

 private:
  // How often Reap looks at the child: waitpid has no timeout, so Reap
  // polls it with WNOHANG, once per run, as the child ends on its own
  // within moments of its connection's close.
  static constexpr std::chrono::milliseconds kReapPoll{10};

  // Whether the child has ended, or there is none: reaps it, without
  // waiting, if it has. An interrupted look says it has not; the next
  // tells.
  [[nodiscard]] bool HasEnded() {
    if (child_ < 0) {
      return true;
    }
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

// What a run of a request renders, as its plan resolves it from the
// scene's layers before anything is created: its frames and where they go.
struct ResolvedRun {
  // The settings' directory, <root>/<scene>/<settings>, the parent of the
  // run directories of the scene's render settings.
  std::filesystem::path settings_directory;
  // The run directory, in the settings' directory, named after the frames.
  std::filesystem::path directory;
  // The name of its render settings prim: "final".
  std::string settings;
  // The path of its render settings prim: "/Render/final".
  std::string settings_path;
  // The frames it renders.
  umbra::Frames frames;
};

// The run of `request`: reads the scene's render settings, its products'
// names and its time codes from its layers, without their payloads, works
// out its frames and names its run directory, which it does not look at.
// Reports its error and gives its exit code when it fails: a usage error
// when it renders several frames and a product's name has no frame token;
// a failure when the scene cannot be read or its frames are invalid.
std::expected<ResolvedRun, int> ResolveRun(const RenderRequest& request) {
  auto read = delegate::ReadRenderPlan(request.scene, request.settings);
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
  return ResolvedRun{
      .settings_directory = resume::SettingsDirectory(
          request.root, request.scene, read->settings),
      .directory = resume::RunDirectory(
          request.root, request.scene, read->settings,
          range.has_value() ? std::optional(resume::RunFrames{
                                  .first = range->start,
                                  .last = range->end,
                                  .step = frames->step(),
                              })
                            : std::nullopt),
      .settings = std::move(read->settings),
      .settings_path = std::move(read->settings_path),
      .frames = *frames,
  };
}

// What a run does, as its plan decides before it starts: its run directory,
// whether it resumes, and its frames.
struct RunPlan {
  // The run directory, which the products' relative files resolve against.
  std::string directory;
  // Whether it resumes from the checkpoint its run directory holds, or
  // starts anew, the directory missing or empty.
  coordinator::RunStart start = coordinator::RunStart::kNew;
  // The frames it renders.
  umbra::Frames frames;
  // The path of its render settings prim.
  std::string settings_path;
  // The scene's file, absolute and normal, as the render nodes open it.
  std::string scene;
};

// The file `scene`, absolute and normal. Fails with kUnavailable when the
// working directory cannot be read, as when it was removed.
std::expected<std::string, Error> AbsoluteScene(std::string_view scene) {
  std::error_code error;
  const std::filesystem::path absolute =
      std::filesystem::absolute(scene, error);
  if (error) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot resolve the scene '{}': {}", scene,
                          error.message())));
  }
  return absolute.lexically_normal().string();
}

// The plan of `request`: resolves its run (ResolveRun), then classifies its
// run directory, which it leaves as it is: StartRun creates it. Reports its
// error and gives its exit code when it fails: as ResolveRun does, or a
// usage error when the run directory holds files and no checkpoint, a
// failure when it or the scene's absolute path cannot be used.
std::expected<RunPlan, int> PlanRun(const RenderRequest& request) {
  auto run = ResolveRun(request);
  if (!run.has_value()) {
    return std::unexpected(run.error());
  }
  auto scene = AbsoluteScene(request.scene);
  if (!scene.has_value()) {
    return std::unexpected(Failure(scene.error()));
  }
  const auto state = resume::ClassifyRunDirectory(run->directory);
  if (!state.has_value()) {
    return std::unexpected(state.error().code() == ErrorCode::kInvalidArgument
                               ? UsageError(state.error())
                               : Failure(state.error()));
  }
  return RunPlan{
      .directory = run->directory.string(),
      .start = *state == resume::RunDirectoryState::kResumable
                   ? coordinator::RunStart::kResume
                   : coordinator::RunStart::kNew,
      .frames = run->frames,
      .settings_path = std::move(run->settings_path),
      .scene = *std::move(scene),
  };
}

// The time code of each of `frames`, in their order: one none for the
// default time.
std::vector<std::optional<double>> TimeCodesOf(const umbra::Frames& frames) {
  std::vector<std::optional<double>> time_codes;
  time_codes.reserve(frames.count());
  for (std::uint64_t index = 0; index < frames.count(); ++index) {
    time_codes.push_back(frames.At(index));
  }
  return time_codes;
}

// The version of the fields of the line `umbra render --dry-run` prints,
// which the README documents and penumbra checks: a format that outlives a
// build, since penumbra reads the line of whichever build a job's image
// holds (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
constexpr int kDryRunSchema = 1;

// The line `umbra render --dry-run` prints for `run` of `request`: the
// version of its fields, the scene's name, the settings' name, the
// settings' directory, absolute, and the time codes it would render, null
// for the default time.
ext::json::Value DryRunLine(const RenderRequest& request,
                            const ResolvedRun& run) {
  ext::json::Array frames;
  for (const std::optional<double> time_code : TimeCodesOf(run.frames)) {
    frames.push_back(time_code.has_value() ? ext::json::Value(*time_code)
                                           : ext::json::Value(nullptr));
  }
  std::error_code error;
  std::filesystem::path directory =
      std::filesystem::absolute(run.settings_directory, error);
  if (error) {
    directory = run.settings_directory;
  }
  std::string scene = std::filesystem::path(request.scene).stem().string();
  return ext::json::Object{
      {.name = "schema", .value = kDryRunSchema},
      {.name = "scene", .value = std::move(scene)},
      {.name = "settings", .value = run.settings},
      {.name = "directory", .value = directory.lexically_normal().string()},
      {.name = "frames", .value = std::move(frames)},
  };
}

// `umbra render --dry-run` of `request`: resolves its run as a render does
// before it renders, and prints DryRunLine on stdout. Writes nothing,
// creates no directory and does not look at the run directory, which is
// the business of whatever runs the render; starts no render node and
// claims no cluster, and leaves --devices to the machine that renders.
// Gives 0 when the render would start, and 2, its error reported, when it
// would not.
int DryRun(const RenderRequest& request) {
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto run = ResolveRun(request);
  if (!run.has_value()) {
    return kExitUsage;
  }
  const auto line = ext::json::Serialize(DryRunLine(request, *run));
  if (!line.has_value()) {
    return Failure(line.error());
  }
  std::print(stdout, "{}\n", *line);
  return kExitSuccess;
}

// Starts the run of `plan` in its run directory, once nothing but its
// frames is left to fail: creates the directory, if it is missing. Reports
// its error and gives its exit code, a failure, when it cannot be created.
// Gives the report in it, which replaces the files of the frames a resumed
// run renders again.
std::expected<umbra::StatsReport, int> StartRun(const RunPlan& plan) {
  const std::filesystem::path directory(plan.directory);
  if (auto created = resume::CreateRunDirectory(directory);
      !created.has_value()) {
    return std::unexpected(Failure(created.error()));
  }
  return umbra::StatsReport(directory);
}

// What asks the render to stop: the signals of the process, once its run
// has started. A signal handler reaches nothing but a global.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
render::RunControl run_control;

// Whether stderr is a terminal, read as the handlers are installed: a
// handler may ask nothing of the system it need not.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
bool stderr_is_terminal = false;

// What a stop signal gets once the run stops as `stopping` says: the run
// goes on stopping, and only Ctrl-\ ends umbra at once. When stderr is a
// terminal, the progress line is cleared first, and drawn again below by
// its next redraw.
std::string_view AlreadyStopping(render::RunStop stopping) {
  // Back to the start of the line, and clear it: ESC [ K.
  static constexpr std::string_view kSuspending =
      "\r\x1b[Kalready suspending; Ctrl-\\ ends at once\n";
  static constexpr std::string_view kCancelling =
      "\r\x1b[Kalready cancelling; Ctrl-\\ ends at once\n";
  // The "\r\x1b[K" before the text.
  static constexpr std::size_t kClear = 4;
  const std::string_view line =
      stopping == render::RunStop::kCancel ? kCancelling : kSuspending;
  return stderr_is_terminal ? line : line.substr(kClear);
}

// The handler of SIGINT, SIGTERM and SIGTSTP in a render: counts SIGINT,
// for the coordinator to confirm, and has SIGTERM and SIGTSTP suspend the
// run (RunControl::Signal); one that arrives once the run stops changes
// nothing, and says so. Only async-signal-safe calls: atomics, and write;
// errno is kept for the thread it interrupts.
extern "C" void RequestRunStop(int signal) {
  const int saved = errno;
  const render::SignalTaken taken =
      run_control.Signal(signal == SIGINT ? render::StopSignal::kInterrupt
                                          : render::StopSignal::kSuspend);
  if (taken == render::SignalTaken::kIgnored) {
    const std::string_view line = AlreadyStopping(run_control.requested());
    // Nothing is left to do if it cannot be written.
    [[maybe_unused]] const auto written =
        write(STDERR_FILENO, line.data(), line.size());
  }
  errno = saved;
}

// Has SIGINT ask to cancel the render, and SIGTERM and SIGTSTP suspend
// it, as RequestRunStop does. SA_RESTART resumes the system calls a signal
// interrupts, which the render's threads make and do not all retry. Fails
// with kUnavailable when the system refuses a handler.
std::expected<void, Error> HandleRunSignals() {
  stderr_is_terminal = isatty(STDERR_FILENO) == 1;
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

// The checkpoints of the run whose plan is `plan`: written every
// coordinator::kCheckpointInterval to `checkpoint` in the run directory,
// and resumed from when the plan says so.
coordinator::RunCheckpoints CheckpointsOf(const RunPlan& plan) {
  BuildIdentity build = ThisBuildIdentity();
  return {
      .path = (std::filesystem::path(plan.directory) / resume::kCheckpointFile)
                  .string(),
      .interval = coordinator::kCheckpointInterval,
      .version = std::move(build.version),
      .commit = std::move(build.commit),
      .start = plan.start,
  };
}

// The exit status of the run whose plan is `plan`, which ended as
// `figures` say: 0 when it completed, 75 when it was suspended and 130 when
// it was cancelled, the coordinator having said which; or of one that
// failed with its error, a usage error for a checkpoint that cannot be
// resumed (kFailedPrecondition), unreadable or of a run that changed, which
// is kept and which the error says to remove with the run directory.
int ExitOf(const RunPlan& plan,
           const std::expected<coordinator::RunFigures, Error>& figures) {
  if (!figures.has_value()) {
    const Error& error = figures.error();
    return error.code() == ErrorCode::kFailedPrecondition
               ? UsageError(Error(
                     ErrorCode::kInvalidArgument,
                     std::format("render: {}; umbra keeps it: {}",
                                 error.message(),
                                 resume::RemoveToRenderAgain(plan.directory))))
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

// What writes each frame's file of the run `identity` to `report`, which
// outlives it with `identity`. A file that cannot be written is said, and
// the render goes on: its images matter more than its figures.
coordinator::FrameEnded FilesTo(const umbra::StatsReport& report,
                                const umbra::RunIdentity& identity) {
  return [&report, &identity](const coordinator::FrameReport& frame) {
    if (auto written = report.Write(identity, frame); !written.has_value()) {
      UMBRA_LOG_ERROR(kCore, "{}", written.error().message());
    }
  };
}

// The run `request` asks for, whose plan is `plan`, on `display`, if any,
// its frames' files written by `report`, as of the run `identity`, its
// stop asked by run_control.
coordinator::RunRequest RunRequestOf(const RenderRequest& request,
                                     const RunPlan& plan,
                                     render::Display* UMBRA_NULLABLE display,
                                     const umbra::StatsReport& report,
                                     const umbra::RunIdentity& identity) {
  return {
      .scene = plan.scene,
      .settings = request.settings,
      .directory = plan.directory,
      .frames = TimeCodesOf(plan.frames),
      .display = display,
      .writing = {},
      .frame_ended = FilesTo(report, identity),
      .cluster = request.cluster.cluster.has_value()
                     ? coordinator::Cluster::kYes
                     : coordinator::Cluster::kNo,
      .checkpoints = CheckpointsOf(plan),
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
// coordinator, and writes each frame's file of its report. The run fails
// once `child`, the render node of the fork, if any, ends before it joins.
// Gives umbra's exit status.
int CoordinateRender(const RenderRequest& request, Listening& listening,
                     ForkedRenderNode& child) {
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
  auto report = StartRun(*plan);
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
  coordinator::RunRequest run =
      RunRequestOf(request, *plan, display.has_value() ? &*display : nullptr,
                   *report, identity);
  if (HasOwnRenderNode(request)) {
    // The render node of the fork, which outlives the run, said gone once
    // it ends.
    run.awaited = [&child] { return child.JoinOutlook(); };
  }
  return ExitOf(*plan, coordinator::Coordinate(*listening.listener, run));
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

// Renders `request`, its options read, with `global`, umbra's global
// options: listens, forks its render node, initializes the libraries and
// coordinates the run, then reaps the render node. Gives umbra's exit
// status; the child of the fork, its own.
int RenderOn(const cli::ParsedCommand& global, const RenderRequest& request) {
  WarnOpenCluster(request.cluster, ClusterEnd::kCoordinator);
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
  core::NameThreadPoolWorkers();
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  if (auto shown = ShowDevices(global, request); !shown.has_value()) {
    return UsageError(shown.error());
  }
  const int status = CoordinateRender(request, *listening, child);
  // The run is over: its connections are closed, and the render node of
  // the fork ends once it sees it; the sockets close first, so that a
  // child still starting finds no coordinator.
  listening->Close();
  child.Reap(std::chrono::duration_cast<std::chrono::milliseconds>(
      2 * remote::kSilence));
  return status;
}

}  // namespace

int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render) {
  // The render's options are checked before anything is started, so that
  // a usage error costs nothing.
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
