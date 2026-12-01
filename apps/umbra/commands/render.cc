// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra render` plans, starts, renders and ends its run. See
// apps/umbra/commands/render.h for its steps.
//
// The stop signals reach the run through one global, run_control, since a
// signal handler reaches nothing but a global: the first SIGINT asks the
// run to cancel, and the first SIGTERM or SIGTSTP to suspend; a second
// signal, while the run stops, ends umbra at once.

#include "commands/render.h"

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "checkpoint.h"
#include "checkpoint_thread.h"
#include "command_line.h"
#include "commands/command.h"
#include "device_listing.h"
#include "devices.h"
#include "frames.h"
#include "product_file.h"
#include "resume.h"
#include "run_directory.h"
#include "stats_report.h"
#include "tev.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/build_info.h"
#include "umbra/core/error.h"
#include "umbra/core/io_wait.h"
#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/version.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/discovery/announcer.h"
#include "umbra/ext/mdns/socket.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/remote/workers.h"

namespace umbra::commands {
namespace {

using core::Error;
using core::ErrorCode;

// The block a render starts with, on stderr: umbra's version and build, and
// the devices it renders on. -q hides it.
void PrintRenderBlock(const umbra::devices::Hardware& hardware,
                      std::span<const umbra::devices::RenderDevice> chosen) {
  const umbra::core::BuildInfo build = umbra::core::GetBuildInfo();
  std::print(stderr, "umbra version {} ({}, {})\n{}", umbra::core::Version(),
             build.build_type, build.arch,
             umbra::devices::FormatRenderDevices(hardware, chosen));
}

// Whether a render writes the report of --stats.
enum class Report : std::uint8_t {
  // No report file is opened or written.
  kNone,
  // stats.jsonl in the run directory.
  kStats,
};

// How a render starts its run.
enum class RunStart : std::uint8_t {
  // A new run, in an empty or missing run directory, or one --overwrite
  // empties.
  kNew,
  // The run whose checkpoint is in the run directory, continued from it
  // (--resume).
  kResume,
};

// What `umbra render` renders: its scene, how to load it, its frames, and
// the devices it renders them on and the display it shows them on.
struct RenderRequest {
  // The path of the USD file to render, as given; viewing argv.
  std::string_view scene;
  // How to load it: the RenderSettings prim of --settings, or the stage's.
  umbra::delegate::LoadOptions options;
  // The frames of --frames, or none for the stage's.
  std::optional<umbra::FrameRange> frames;
  // The time codes between two frames, of --step: above 0.
  double step = 1.0;
  // The devices of --devices, or empty for all of them.
  std::string_view devices;
  // The tev of --display, if any.
  std::optional<umbra::TevAddress> display;
  // The root of the run directories, of --root, or kDefaultRoot; viewing
  // argv or static.
  std::string_view root = umbra::kDefaultRoot;
  // Whether --overwrite empties the run directory first.
  umbra::Overwrite overwrite = umbra::Overwrite::kNo;
  // Whether --resume continues the run of the run directory.
  RunStart start = RunStart::kNew;
  // Whether --stats asks for the report.
  Report report = Report::kNone;
  // How often it writes its checkpoint, of --checkpoint-interval; none for
  // --no-checkpoint.
  std::optional<std::chrono::seconds> checkpoint_interval =
      umbra::kDefaultCheckpointInterval;
  // The cluster it coordinates, if any.
  ClusterOptions cluster;
};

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
  if (request.overwrite == umbra::Overwrite::kYes) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 "render: --resume continues the run of the "
                                 "run directory, which --overwrite deletes; "
                                 "give one of them"));
  }
  request.start = RunStart::kResume;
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
      .options =
          {
              .settings = std::string(render.Value("settings")),
              .directory = {},
          },
      .frames = std::nullopt,
      .step = 1.0,
      .devices = render.Value("devices"),
      .display = std::move(*display),
      .root =
          render.Count("root") > 0 ? render.Value("root") : umbra::kDefaultRoot,
      .overwrite = render.Count("overwrite") > 0 ? umbra::Overwrite::kYes
                                                 : umbra::Overwrite::kNo,
      .start = RunStart::kNew,
      .report = render.Count("stats") > 0 ? Report::kStats : Report::kNone,
      .checkpoint_interval = umbra::kDefaultCheckpointInterval,
      .cluster = *cluster,
  };
  const auto parsed = ParseRunOptions(render, request).and_then([&] {
    return ParseFrameOptions(render, request);
  });
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  return request;
}

// The report of --stats, open, and the run it reports.
struct RunReport {
  // The file the lines go to.
  umbra::StatsReport report;
  // What every line says of the run.
  umbra::RunIdentity run;
};

// Writes `product` of `frame`, at the stage's `time_codes_per_second`, as a
// phase of the render, "Writing <file>", which keeps its time, the bytes
// written and its IO (include/umbra/core/io_wait.h) in `statistics`, and
// logs its vars, channels, compression and IO at debug.
std::expected<void, Error> WritePhase(
    const umbra::delegate::RenderedProduct& product,
    std::optional<double> frame, double time_codes_per_second,
    umbra::delegate::WriteStatistics& statistics) {
  // The IO is read over the phase's span: the meter starts before it, and
  // is read as it finishes.
  const umbra::core::IoMeter meter;
  // The phase ends, failed, before the error is reported.
  umbra::core::ProgressPhase phase(
      std::format("Writing {}", product.product->file), "files", 1);
  const auto written =
      umbra::WriteProduct(product, frame, time_codes_per_second);
  if (!written.has_value()) {
    return std::unexpected(written.error());
  }
  phase.Add(1);
  const umbra::core::PhaseSize bytes{
      .value = written->bytes,
      .noun = "",
      .unit = umbra::core::SizeUnit::kBytes,
  };
  statistics = {
      .time = phase.Finish({bytes}),
      .files = 1,
      .bytes = written->bytes,
      .vars = product.vars.size(),
      .channels = written->channels,
      .compression = std::string(umbra::ext::oiio::kExrCompression),
      .io = meter.Read(),
  };
  UMBRA_LOG_DEBUG(kOiio, "write {}: {} vars, {} channels, {} compression; {}",
                  product.product->file, statistics.vars, statistics.channels,
                  statistics.compression,
                  umbra::core::FormatIoFigures(statistics.io));
  return {};
}

// Finishes the oldest frame started in `session`, `frame`, writes its
// products, each by WritePhase, while the devices render the next frame,
// keeps the figures of the checkpoints written meanwhile, if any, ends the
// frame and writes its line to `report`, if any. Writes nothing when the
// run was asked to stop before the frame rendered whole.
std::expected<umbra::delegate::FrameEnd, Error> FinishAndWrite(
    umbra::delegate::Session& session, std::optional<double> frame,
    umbra::Checkpoints* UMBRA_NULLABLE checkpoints,
    RunReport* UMBRA_NULLABLE report) {
  const auto rendered = session.FinishFrame();
  if (!rendered.has_value() ||
      *rendered == umbra::delegate::FrameEnd::kStopped) {
    return rendered;
  }
  for (const auto& [product, statistics] :
       std::views::zip(session.Rendered(), session.statistics().products)) {
    if (auto written = WritePhase(
            product, frame, session.time_codes_per_second(), statistics.write);
        !written.has_value()) {
      return std::unexpected(written.error());
    }
  }
  if (checkpoints != nullptr) {
    session.statistics().checkpoints = checkpoints->TakeStatistics();
  }
  session.EndFrame();
  if (report == nullptr) {
    return rendered;
  }
  return report->report.Write(report->run, session).transform([&] {
    return *rendered;
  });
}

// What a run does, as its plan decides before it starts: how it loads the
// scene, its products written in the run directory, and its frames.
struct RunPlan {
  // The options of the request, with the run directory.
  umbra::delegate::LoadOptions options;
  // The frames it renders.
  umbra::Frames frames;
  // The path of its render settings prim.
  std::string settings_path;
  // What its report says of it, with --stats; none without.
  std::optional<umbra::RunIdentity> report;
};

// Starts the run of `plan`, as `request` asks, in its run directory, once
// nothing but its frames is left to fail: for a new run, creates the
// directory, or empties it for --overwrite; then opens the report of
// --stats in it, if `plan` has one, after the lines it holds for a resumed
// run. Reports its error and gives its exit code when it fails: a usage
// error when the directory has gained files since the plan checked it,
// without --overwrite; a failure when it cannot be used or the report
// cannot be opened, after the directory was emptied. Gives the report, or
// none without --stats.
std::expected<std::optional<RunReport>, int> StartRun(
    const RunPlan& plan, const RenderRequest& request) {
  const std::filesystem::path directory(plan.options.directory);
  if (auto prepared =
          request.start == RunStart::kResume
              ? std::expected<void, Error>()
              : umbra::PrepareRunDirectory(directory, request.overwrite);
      !prepared.has_value()) {
    return std::unexpected(prepared.error().code() ==
                                   ErrorCode::kInvalidArgument
                               ? UsageError(prepared.error())
                               : Failure(prepared.error()));
  }
  if (!plan.report.has_value()) {
    return std::nullopt;
  }
  auto file = umbra::StatsReport::Open((directory / umbra::kStatsFile).string(),
                                       request.start == RunStart::kResume
                                           ? umbra::ReportStart::kAppend
                                           : umbra::ReportStart::kTruncate);
  if (!file.has_value()) {
    return std::unexpected(Failure(file.error()));
  }
  return RunReport{.report = std::move(*file), .run = *plan.report};
}

// What asks the render to stop: the signals of the process, once its run
// has started. A signal handler reaches nothing but a global.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
umbra::delegate::RunControl run_control;

// The handler of SIGINT, SIGTERM and SIGTSTP in a render: the first asks
// the run to cancel, for SIGINT, or to suspend; a second, while the run
// stops, ends umbra at once, as a failure, leaving the last periodic
// checkpoint. Only async-signal-safe calls: an atomic, and _exit.
extern "C" void RequestRunStop(int signal) {
  if (run_control.requested() != umbra::delegate::RunStop::kNone) {
    _exit(kExitFailure);
  }
  run_control.Request(signal == SIGINT ? umbra::delegate::RunStop::kCancel
                                       : umbra::delegate::RunStop::kSuspend);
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

// What a checkpoint says of a render of `request`, whose plan is `plan`, in
// `session`: umbra's version and commit, the scene's canonical path, the
// settings and a digest of each of the stage's layers. Fails when a layer
// cannot be read.
std::expected<umbra::CheckpointIdentity, Error> CheckpointIdentityOf(
    const RenderRequest& request, const RunPlan& plan,
    const umbra::delegate::Session& session) {
  auto layers = umbra::DigestLayers(session.Layers());
  if (!layers.has_value()) {
    return std::unexpected(layers.error());
  }
  return umbra::CheckpointIdentity{
      .umbra = std::string(umbra::core::Version()),
      .commit = ShortCommit(umbra::core::GetBuildInfo().commit),
      .scene = umbra::CanonicalScenePath(request.scene),
      .settings = plan.settings_path,
      .layers = *std::move(layers),
  };
}

// Suspends a render, its devices stopped: writes its checkpoint once more
// to `path` with `checkpoints`, unless --no-checkpoint gave none. Gives
// umbra's exit status.
int Suspend(umbra::Checkpoints* UMBRA_NULLABLE checkpoints,
            const std::string& path) {
  if (checkpoints == nullptr) {
    UMBRA_LOG_INFO(kCore,
                   "Suspended, with no checkpoint (--no-checkpoint): the "
                   "frame in progress is lost");
    return kExitSuspended;
  }
  const auto written = checkpoints->WriteNow();
  if (!written.has_value()) {
    return Failure(written.error());
  }
  if (*written) {
    UMBRA_LOG_INFO(kCore, "Suspended: the checkpoint is {}", path);
  }
  return kExitSuspended;
}

// Ends a render whose last frame ended as `last` says, with `checkpoints`
// written to `path`, if any: a run that completed deletes its checkpoint;
// one suspended writes it once more, as Suspend does; one cancelled deletes
// it. Gives umbra's exit status.
int EndRun(const umbra::delegate::Session& session,
           umbra::delegate::FrameEnd last,
           umbra::Checkpoints* UMBRA_NULLABLE checkpoints,
           const std::string& path) {
  if (checkpoints != nullptr) {
    checkpoints->Stop();
  }
  const umbra::delegate::RunStop requested =
      last == umbra::delegate::FrameEnd::kStopped
          ? run_control.requested()
          : umbra::delegate::RunStop::kNone;
  if (requested == umbra::delegate::RunStop::kSuspend) {
    return Suspend(checkpoints, path);
  }
  if (auto removed = umbra::RemoveCheckpoint(path); !removed.has_value()) {
    return Failure(removed.error());
  }
  if (requested == umbra::delegate::RunStop::kCancel) {
    UMBRA_LOG_INFO(kCore,
                   "Cancelled: the frame in progress is not written, and the "
                   "frames written before it stay");
    return kExitCancelled;
  }
  session.EndRender();
  return kExitSuccess;
}

// What a checkpoint says of the run of `request`, whose plan is `plan`, in
// `session`, as CheckpointIdentityOf gives it, when a checkpoint is written
// or resumed from; none for a new run with --no-checkpoint, so that its
// layers are not digested for nothing. Fails as CheckpointIdentityOf does.
std::expected<std::optional<umbra::CheckpointIdentity>, Error> IdentityIfUsed(
    const RenderRequest& request, const RunPlan& plan,
    const umbra::delegate::Session& session) {
  if (!request.checkpoint_interval.has_value() &&
      request.start == RunStart::kNew) {
    return std::nullopt;
  }
  return CheckpointIdentityOf(request, plan, session);
}

// The checkpoints of a render of `request` in `session`, the run
// `identity`, written to `path`: none with --no-checkpoint.
std::unique_ptr<umbra::Checkpoints> StartCheckpoints(
    const RenderRequest& request, umbra::delegate::Session& session,
    const std::string& path,
    const std::optional<umbra::CheckpointIdentity>& identity) {
  if (!request.checkpoint_interval.has_value() || !identity.has_value()) {
    return nullptr;
  }
  return std::make_unique<umbra::Checkpoints>(session, path, *identity,
                                              *request.checkpoint_interval);
}

// The index among `frames` of the frame `frame`, as a checkpoint names it,
// if it is one of them.
std::optional<std::uint64_t> IndexOf(const umbra::Frames& frames,
                                     std::optional<double> frame) {
  for (std::uint64_t index = 0; index < frames.count(); ++index) {
    if (frames.At(index) == frame) {
      return index;
    }
  }
  return std::nullopt;
}

// Where the run of `request`, whose plan is `plan`, starts in `session`:
// the index of its first frame to render, 0 for a new run. A resumed run
// reads its checkpoint at `path`, refuses when the run `identity` is not
// the checkpoint's or its frames in progress are not the plan's, one after
// the other, and has the session take up the checkpoint's frames, starting
// at the oldest: the frames before it are written. Reports its error and gives
// its exit code when it refuses, as a usage error, or cannot read the
// checkpoint, as a failure.
std::expected<std::uint64_t, int> ResumeAt(
    const RenderRequest& request, const RunPlan& plan,
    umbra::delegate::Session& session,
    const std::optional<umbra::CheckpointIdentity>& identity,
    const std::string& path) {
  if (request.start == RunStart::kNew || !identity.has_value()) {
    return 0;
  }
  auto stored = umbra::ReadCheckpoint(path);
  if (!stored.has_value()) {
    return std::unexpected(Failure(stored.error()));
  }
  const auto refused = [&](std::string_view why) {
    return std::unexpected(UsageError(Error(
        ErrorCode::kInvalidArgument,
        std::format("render: --resume: the run in '{}' cannot be resumed: {}; "
                    "render it anew with --overwrite",
                    plan.options.directory, why))));
  };
  if (auto same = umbra::CheckSameRun(*stored, *identity); !same.has_value()) {
    return refused(same.error().message());
  }
  const std::optional<double> oldest = stored->frames.front().frame;
  const std::optional<std::uint64_t> first = IndexOf(plan.frames, oldest);
  // A second frame in progress is the plan's next.
  const bool follows =
      stored->frames.size() < 2 ||
      (first.has_value() && *first + 1 < plan.frames.count() &&
       plan.frames.At(*first + 1) == stored->frames.at(1).frame);
  if (!first.has_value() || !follows) {
    return refused(
        "the frames of its checkpoint are not among the frames to "
        "render: --frames or --step changed");
  }
  UMBRA_LOG_INFO(kCore, "Resuming the run in '{}' from its checkpoint, at {}",
                 plan.options.directory,
                 oldest.has_value() ? std::format("frame {}", *oldest)
                                    : std::string("the default time"));
  session.Resume(std::move(stored->frames));
  return *first;
}

// Starts in `session` the frame of `frames` after the one at `index`, if
// there is one.
std::expected<void, Error> StartAfter(umbra::delegate::Session& session,
                                      const umbra::Frames& frames,
                                      std::uint64_t index) {
  if (index + 1 >= frames.count()) {
    return {};
  }
  return session.StartFrame(frames.At(index + 1));
}

// Renders and writes `frames` in `session` from the one at `first`, until
// one fails, or the run is asked to stop, keeping `checkpoints`, if any, on
// the oldest frame not written. Each frame after the first starts as soon
// as the one before is finished and written, so that the session syncs it
// while the devices render the frame before
// (docs/adr/0027-devices-run-one-frame-ahead.md); each frame is finished
// and written as FinishAndWrite does. Gives how the last frame ended.
std::expected<umbra::delegate::FrameEnd, Error> RenderEach(
    umbra::delegate::Session& session, const umbra::Frames& frames,
    std::uint64_t first, umbra::Checkpoints* UMBRA_NULLABLE checkpoints,
    RunReport* UMBRA_NULLABLE report) {
  auto last = umbra::delegate::FrameEnd::kRendered;
  if (first >= frames.count()) {
    return last;
  }
  if (auto started = session.StartFrame(frames.At(first));
      !started.has_value()) {
    return std::unexpected(started.error());
  }
  for (std::uint64_t index = first;
       index < frames.count() && last == umbra::delegate::FrameEnd::kRendered;
       ++index) {
    if (auto started = StartAfter(session, frames, index);
        !started.has_value()) {
      return std::unexpected(started.error());
    }
    if (checkpoints != nullptr) {
      checkpoints->SetFrame(frames.At(index));
    }
    const auto rendered =
        FinishAndWrite(session, frames.At(index), checkpoints, report);
    if (!rendered.has_value()) {
      return rendered;
    }
    last = *rendered;
  }
  return last;
}

// Warns, for frames at time codes, when the stage's rate in `session` has
// no fraction, so that the frames' files carry none.
void WarnOfRate(const umbra::delegate::Session& session,
                const umbra::Frames& frames) {
  const double rate = session.time_codes_per_second();
  if (frames.At(0).has_value() && !umbra::FrameRateOf(rate).has_value()) {
    UMBRA_LOG_WARNING(kCore,
                      "The stage's timeCodesPerSecond, {}, is no frame rate; "
                      "the files will carry no framesPerSecond",
                      rate);
  }
}

// Renders the run of `request`, whose plan is `plan`, in `session`, once
// it has started, writing each frame's line to `report`, if any: resumes
// it from its checkpoint for --resume, writes its checkpoints, unless
// --no-checkpoint, renders and writes its frames, and ends it. Gives
// umbra's exit status.
int RenderRun(const RenderRequest& request, const RunPlan& plan,
              umbra::delegate::Session& session,
              RunReport* UMBRA_NULLABLE report) {
  const std::string checkpoint =
      (std::filesystem::path(plan.options.directory) / umbra::kCheckpointFile)
          .string();
  const auto identity = IdentityIfUsed(request, plan, session);
  if (!identity.has_value()) {
    return Failure(identity.error());
  }
  const auto first = ResumeAt(request, plan, session, *identity, checkpoint);
  if (!first.has_value()) {
    return first.error();
  }
  // Stopped before the session, which outlives this call, is destroyed.
  const std::unique_ptr<umbra::Checkpoints> checkpoints =
      StartCheckpoints(request, session, checkpoint, *identity);
  WarnOfRate(session, plan.frames);
  const auto last =
      RenderEach(session, plan.frames, *first, checkpoints.get(), report);
  if (!last.has_value()) {
    return Failure(last.error());
  }
  return EndRun(session, *last, checkpoints.get(), checkpoint);
}

// Renders the frames of `plan` of `request`'s scene on `devices`, denoising
// on the GPU of `gpus` it chooses, starts the run once the session is open,
// writes its products, and writes each frame's line to its report, if any.
// After the run directory is emptied, the run can still fail before a file
// is written: when the report cannot be opened, the signals cannot be
// handled or a layer cannot be digested, and in the first frame's sync,
// commit (a product's file not writable, invalid settings), render or
// denoise. A run that fails keeps its last checkpoint.
int RenderFrames(const RenderRequest& request, const RunPlan& plan,
                 std::span<umbra::device::Device* const> devices,
                 std::span<const umbra::delegate::Gpu> gpus) {
  // The display outlives the session, which holds a pointer to it.
  std::optional<umbra::TevDisplay> display;
  if (request.display.has_value()) {
    display.emplace(*request.display);
  }
  const auto session =
      umbra::delegate::OpenSession(request.scene, plan.options, devices, gpus,
                                   display.has_value() ? &*display : nullptr);
  if (!session.has_value()) {
    return Failure(session.error());
  }
  (*session)->SetRunControl(run_control);
  auto report = StartRun(plan, request);
  if (!report.has_value()) {
    return report.error();
  }
  if (auto handled = HandleRunSignals(); !handled.has_value()) {
    return Failure(handled.error());
  }
  return RenderRun(request, plan, **session,
                   report->has_value() ? &**report : nullptr);
}

// What the report says of a render of `request` on `chosen`, among
// `hardware`: umbra's version and commit, the scene and the devices.
umbra::RunIdentity IdentityOf(
    const RenderRequest& request, const umbra::devices::Hardware& hardware,
    std::span<const umbra::devices::RenderDevice> chosen) {
  umbra::RunIdentity run{
      .umbra = std::string(umbra::core::Version()),
      .commit = ShortCommit(umbra::core::GetBuildInfo().commit),
      .scene = std::string(request.scene),
      .devices = {},
  };
  for (const umbra::devices::RenderDevice& device : chosen) {
    run.devices.push_back({
        .name = device.name,
        .model = umbra::devices::DeviceModel(hardware, device),
    });
  }
  return run;
}

// A coordinator's presence on the network: the socket its workers connect
// to, and the announcement of its cluster, which names the socket's port.
struct Coordination {
  // Listens for the workers; declared first, so that it closes after the
  // announcement is withdrawn.
  std::unique_ptr<umbra::cluster::TcpListener> listener;
  // Claims the cluster's name; destroying it withdraws the announcement.
  std::unique_ptr<umbra::discovery::Announcer> announcer;
};

// Listens for the workers of `options`' cluster, if it names one, and
// claims its name, on its interface, if it names one: the listening socket
// on that interface's address, and on the port of --port, if it names one.
// Returns nullopt for a render without a cluster. Fails when no socket
// opens, the port is in use, or another machine announces the cluster.
std::expected<std::optional<Coordination>, Error> Coordinate(
    const ClusterOptions& options) {
  if (!options.cluster.has_value()) {
    return std::nullopt;
  }
  auto sockets = umbra::ext::mdns::OpenSockets(options.interface);
  if (!sockets.has_value()) {
    return std::unexpected(sockets.error());
  }
  // On the interface's address, or on every address (0.0.0.0), and on the
  // port of --port, or one the system chooses (0).
  umbra::cluster::Endpoint where;
  if (options.interface.has_value()) {
    where.address = sockets->front().address().octets;
  }
  where.port = options.port.value_or(0);
  auto listener = umbra::cluster::TcpListener::Open(where);
  if (!listener.has_value()) {
    return std::unexpected(listener.error());
  }
  const umbra::discovery::Service service{
      .cluster = *options.cluster,
      .port = (*listener)->port(),
      .protocol = umbra::cluster::kProtocolVersion,
  };
  auto announcer =
      umbra::discovery::Announcer::Start(std::move(*sockets), service);
  if (!announcer.has_value()) {
    return std::unexpected(announcer.error());
  }
  UMBRA_LOG_INFO(kCluster, "Coordinating cluster '{}' from {}, port {}",
                 service.cluster, (*announcer)->host(), service.port);
  return Coordination{
      .listener = std::move(*listener),
      .announcer = std::move(*announcer),
  };
}

// Claims the cluster of `request`, if any, creates the devices of `chosen`,
// with the cluster's workers after them, and renders every frame of `plan`
// on them. Only this process, the coordinator, writes files: the workers
// send it what they render.
int RenderOn(const RenderRequest& request, const RunPlan& plan,
             std::span<const umbra::devices::RenderDevice> chosen) {
  // Withdrawn when the render returns, whether it succeeded or not.
  const auto coordination = Coordinate(request.cluster);
  if (!coordination.has_value()) {
    return Failure(coordination.error());
  }
  const auto created = umbra::devices::CreateDevices(chosen);
  if (!created.has_value()) {
    return Failure(created.error());
  }
  // The workers of the cluster render as the last device, after the
  // coordinator's own; destroyed first, they end the run before the
  // announcement is withdrawn.
  std::vector<umbra::device::Device*> devices = created->devices;
  std::unique_ptr<umbra::remote::Workers> workers;
  if (coordination->has_value()) {
    workers = umbra::remote::Workers::Start(
        *(*coordination)->listener, chosen.empty()
                                        ? umbra::remote::OwnDevices::kNone
                                        : umbra::remote::OwnDevices::kSome);
    devices.push_back(workers.get());
  }
  return RenderFrames(request, plan, devices, created->gpus);
}

// The plan of `request`: reads the scene's render settings, its products'
// names and its time codes from its layers, works out its frames, and
// checks its run directory, which it leaves as it is: StartRun prepares
// it. `report` is what the report of --stats says of the run, if asked
// for. Reports its error and gives its exit code when it fails: a usage
// error when it renders several frames and a product's name has no frame
// token, its run directory holds files and neither --overwrite nor --resume
// is given, or --resume finds no checkpoint there; a failure when the scene
// cannot be read, its frames are invalid, or the run directory cannot be
// used.
std::expected<RunPlan, int> PlanRun(const RenderRequest& request,
                                    std::optional<umbra::RunIdentity> report) {
  const auto read =
      umbra::delegate::ReadRenderPlan(request.scene, request.options);
  if (!read.has_value()) {
    return std::unexpected(Failure(read.error()));
  }
  auto frames = umbra::FramesOf(request.frames, read->time_codes, request.step);
  if (!frames.has_value()) {
    return std::unexpected(Failure(frames.error()));
  }
  if (auto checked = umbra::CheckFrameTokens(read->products, frames->count());
      !checked.has_value()) {
    return std::unexpected(UsageError(checked.error()));
  }
  const std::filesystem::path directory =
      umbra::RunDirectory(request.root, request.scene, read->settings);
  if (auto checked =
          request.start == RunStart::kResume
              ? umbra::CheckResumable(directory)
              : umbra::CheckRunDirectory(directory, request.overwrite);
      !checked.has_value()) {
    return std::unexpected(checked.error().code() == ErrorCode::kInvalidArgument
                               ? UsageError(checked.error())
                               : Failure(checked.error()));
  }
  RunPlan plan{
      .options = request.options,
      .frames = *frames,
      .settings_path = read->settings_path,
      .report = std::move(report),
  };
  plan.options.directory = directory.string();
  return plan;
}

// Renders `request`, once the libraries are initialized: resolves the
// devices, plans the run, shows the devices unless `global` has -q, claims
// its cluster, if any, renders each frame of the scene on them and writes
// its products, and its report, if any, in the run directory.
int RenderScene(const cli::ParsedCommand& global,
                const RenderRequest& request) {
  const auto hardware = umbra::devices::ReadHardware();
  if (!hardware.has_value()) {
    return Failure(hardware.error());
  }
  const auto chosen = umbra::devices::ResolveDevices(
      request.devices, umbra::devices::RenderDevices(*hardware));
  if (!chosen.has_value()) {
    return UsageError(chosen.error());
  }
  if (chosen->empty() && !request.cluster.cluster.has_value()) {
    return UsageError(Error(ErrorCode::kInvalidArgument,
                            "render: --devices=none renders on the workers "
                            "of a cluster, and needs --cluster"));
  }
  const auto plan = PlanRun(
      request, request.report == Report::kStats
                   ? std::optional(IdentityOf(request, *hardware, *chosen))
                   : std::nullopt);
  if (!plan.has_value()) {
    return plan.error();
  }
  if (global.Count("quiet") == 0) {
    PrintRenderBlock(*hardware, *chosen);
  }
  return RenderOn(request, *plan, *chosen);
}

}  // namespace

int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render) {
  // The render's options are checked before the libraries are initialized,
  // which takes a while.
  const auto request = ParseRender(render);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  return RenderScene(global, *request);
}

}  // namespace umbra::commands
