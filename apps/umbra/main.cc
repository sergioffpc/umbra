// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The umbra executable:
//
//   umbra [--version] [-h | --help] [-q | --quiet] <command> [<args>]
//
// `umbra devices` lists the devices it can render on, with their hardware
// (see device_listing.h); `umbra render [--devices=cpu0,gpu0]
// [--settings=<prim>] [--frames=<start>..<end>] [--step=<step>]
// [--root=<dir>] [--overwrite] [--stats] [--no-checkpoint]
// [--checkpoint-interval=<duration>] <scene>` chooses among them
// (devices.h), shows them on stderr, and renders each frame of the scene
// (frames.h) through Hydra, into its run directory (run_directory.h):
// it commits what changed since the last to the devices, which build their
// acceleration structures from it, has them render each render product,
// denoises the color of the products that ask for it through Open Image
// Denoise, on the chosen GPU of the lowest CUDA ordinal or else on the CPU,
// and writes the products as OpenEXR files (product_file.h); with --stats,
// it writes each frame's figures to a JSON Lines report (stats_report.h)
// in the run directory. While it renders, it writes a checkpoint of the
// frame in progress in the run directory every 10 minutes, or every
// --checkpoint-interval, unless --no-checkpoint (checkpoint.h), and deletes
// it once every frame is written. SIGTERM and SIGTSTP suspend the render:
// its devices finish their batches, the checkpoint is written, and umbra
// exits with 75. SIGINT cancels it: its devices finish their batches,
// nothing of the frame in progress is written, the checkpoint is deleted,
// and umbra exits with 130. A second signal ends umbra at once, with 1,
// leaving the last periodic checkpoint (include/umbra/delegate/
// checkpoint.h).
// With --cluster=<name>, it is also the coordinator of that cluster: it
// listens for workers (include/umbra/cluster/tcp_transport.h), claims and
// announces the cluster's name by mDNS while it renders, refusing to start
// when another machine has it, and withdraws it when the run ends
// (include/umbra/discovery/announcer.h); its workers render as one more
// device (include/umbra/remote/workers.h), and --devices=none leaves the
// render to them. `umbra worker --cluster=<name> [--devices=<list>]`
// searches the network for the coordinator of its cluster
// (include/umbra/discovery/finder.h), joins it and renders its run on its
// devices (include/umbra/remote/worker.h), then searches for the next,
// until SIGINT or SIGTERM stops it: in a run, it first leaves it cleanly,
// returning the passes it did not render, and a second signal ends it at
// once. --interface=<name>, in both, limits the announcement, the search
// and the listening socket to one network interface; --port=<port>, in
// `render`, names the port the coordinator listens on, which the system
// chooses otherwise. `umbra encode [--settings=<prim>] [--root=<dir>]
// [--overwrite] [--layer=<name>] <scene>` reads the scene's render settings,
// finds the frames of each product of a completed run in its run directory
// and encodes them into one HDR10 AV1 movie per product, `<product>.mp4`
// beside them (movies.h, include/umbra/movie/encode.h). `umbra version
// [--build-options]` (or `umbra
// --version`) shows the version, and `umbra help [<command>]` (or -h,
// before or after a command) the help.
// Without a command, umbra shows its help and fails; -q silences it.
//
// Diagnostics go to stderr (docs/adr/0002-cli-diagnostics-on-stderr.md):
// errors, warnings and info are shown, -q shows errors only, and the
// UMBRA_LOG variable shows debug and trace messages, on stderr or in a file.
// The progress of each phase of a render goes there too, and -q hides it.
// umbra exits with 0 on success, 1 on failure and 2 on a usage error; a
// render also with 75 when suspended and 130 when cancelled.
//
// The render itself belongs to the render delegate, which syncs the stage
// into host copies and commits them to every device (see
// src/delegate/hydra.h); the devices render each product in sample passes
// (see include/umbra/device/device.h), the render vars it holds are
// described in src/delegate/render_vars.h and the denoise in
// src/delegate/denoiser.h.
//
// 1. Set the main thread's floating-point state (subnormals flushed to
//    zero; see include/umbra/core/floating_point.h) before it computes.
// 2. Parse the command line against the tables below; a malformed one is a
//    usage error.
// 3. Configure diagnostics and progress from -q and UMBRA_LOG, so that
//    every later message, the libraries' included, is filtered.
// 4. Answer --help, --version, `help` and `version` without touching the
//    hardware or the libraries.
// 5. For `worker`, check its options, initialize the libraries, resolve
//    its devices, open the mDNS sockets, then, until a signal stops it,
//    search for the coordinator of its cluster, connect, create the
//    devices, serve the run, and destroy them, which frees the run's render
//    data.
// 6. For `encode`, check its options, initialize the libraries, read the
//    render settings from the scene's layers and check, before encoding
//    anything, its run directory, the frames of every product and every
//    movie's file; then encode each movie in two passes, each ending with
//    its summary line. For `render`, check its options and scene before
//    anything slow, so a usage error costs nothing.
// 7. Initialize the libraries, read the hardware, and either list the
//    devices or resolve the chosen ones. For a render, read its plan from
//    the scene's layers, without their payloads: its frames, refused when
//    there are several and a product's name has no frame token, and its
//    run directory, refused when it holds files without --overwrite. Show
//    the devices, with --cluster listen for workers and claim the
//    cluster's name, so that a name taken stops the render before anything
//    slow, create the devices and, with --cluster, start accepting workers
//    as the render's last device.
// 8. Open a render session on the scene with those devices and the tev
//    display, if any. Only then, once everything that can fail before a
//    frame renders has succeeded, empty the run directory for --overwrite,
//    or create it, and open the report of --stats in it, if asked for, so
//    that a run that cannot start leaves the previous one's files as they
//    were. From then on, SIGINT, SIGTERM and SIGTSTP ask the run to stop,
//    and the checkpoints' thread, unless --no-checkpoint, digests the
//    stage's layers and writes a checkpoint every interval. Then render and
//    write each frame's products in turn, stopping at the first failure or
//    once the run is asked to stop. Each frame ends with its summary line
//    and its line of the report, and a render of several frames with the
//    render's summary line
//    (docs/adr/0023-phases-are-timed-and-reported.md). A run that completes
//    deletes its checkpoint; one that suspends writes it once more, its
//    devices stopped; one cancelled deletes it. The cluster's announcement
//    is withdrawn as the render returns, whether it succeeded or not.

// sigaction and its flags are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
#include "cli/parser.h"
#include "device_listing.h"
#include "devices.h"
#include "frames.h"
#include "movies.h"
#include "product_file.h"
#include "run_directory.h"
#include "stats_report.h"
#include "tev.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/tcp_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/build_info.h"
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/io_wait.h"
#include "umbra/core/log.h"
#include "umbra/core/number_format.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/core/version.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/frame_statistics.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/discovery/announcer.h"
#include "umbra/discovery/cluster.h"
#include "umbra/discovery/finder.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/ext/ffmpeg/ffmpeg.h"
#include "umbra/ext/ffmpeg/movie.h"
#include "umbra/ext/mdns/socket.h"
#include "umbra/ext/ocio/ocio.h"
#include "umbra/ext/oidn/oidn.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/ext/opensubdiv/opensubdiv.h"
#include "umbra/ext/openvdb/openvdb.h"
#include "umbra/ext/osl/osl.h"
#include "umbra/ext/usd/usd.h"
#include "umbra/movie/encode.h"
#include "umbra/remote/worker.h"
#include "umbra/remote/workers.h"

namespace {

using ::umbra::cli::CommandSpec;
using ::umbra::cli::OptionSpec;
using ::umbra::cli::ParsedCommand;
using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::core::LogFilter;
using ::umbra::core::LogLevel;

// The exit statuses (docs/adr/0002-cli-diagnostics-on-stderr.md): success,
// a failure umbra gave up on, and a command line or environment it could
// not accept.
constexpr int kExitSuccess = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;
// A render's: suspended, with a checkpoint to try again from later
// (EX_TEMPFAIL of sysexits.h), and cancelled by SIGINT (128 + SIGINT, as a
// shell reports a process SIGINT ended).
constexpr int kExitSuspended = 75;
constexpr int kExitCancelled = 130;

// -h, --help: taken by umbra and by every command.
constexpr OptionSpec kHelpOption =
    umbra::cli::FlagOption('h', "help", "show this help");

// The options given before a command.
constexpr std::array<OptionSpec, 3> kGlobalOptions = {
    umbra::cli::FlagOption('\0', "version", "show the version"),
    kHelpOption,
    umbra::cli::FlagOption('q', "quiet", "show errors only"),
};

// umbra itself, as the parser and the help see it: its name and global
// options.
constexpr CommandSpec kProgram = {
    .name = "umbra",
    .summary = "umbra, a physically based path tracer.",
    .options = kGlobalOptions,
    .arguments = {},
};

// The options of a command that has no options of its own.
constexpr std::array<OptionSpec, 1> kHelpOnly = {kHelpOption};

// --cluster, taken by `render` and `worker`.
constexpr OptionSpec kClusterOption = umbra::cli::ValueOption(
    '\0', "cluster", "name", {},
    "the cluster to be the coordinator of, announced by mDNS");

// --interface, taken by `render` and `worker`.
constexpr OptionSpec kInterfaceOption = umbra::cli::ValueOption(
    '\0', "interface", "name", {},
    "the network interface of the cluster (default: all)");

// --port, taken by `render` alone: workers find the port by mDNS.
constexpr OptionSpec kPortOption = umbra::cli::ValueOption(
    '\0', "port", "port", {},
    "the TCP port to listen on for the workers of --cluster, from 1 to "
    "65535 (default: one the system chooses)");

// The options of `umbra render`; their values are checked by the functions
// that read them (ResolveDevices, ParseFrames, ParseStep, ParseDisplay,
// PrepareRunDirectory, ParseRunOptions, ParseClusterOptions).
constexpr std::array<OptionSpec, 14> kRenderOptions = {
    umbra::cli::ValueOption('\0', "devices", "list", {},
                            "the devices to render on, or none for the "
                            "workers of --cluster alone (default: all)"),
    umbra::cli::ValueOption('\0', "settings", "prim", {},
                            "the RenderSettings prim to render with "
                            "(default: the stage's)"),
    umbra::cli::ValueOption('\0', "frames", "start..end", {},
                            "the time codes to render, both included, or one "
                            "(default: the stage's start to end)"),
    umbra::cli::ValueOption('\0', "step", "step", {},
                            "the time codes between two frames (default: 1)"),
    umbra::cli::ValueOption('\0', "display", "tev[:host[:port]]", {},
                            "also show the frames in tev as they render "
                            "(an IPv6 host goes in brackets, as [::1]; "
                            "default port: 14158)"),
    umbra::cli::ValueOption('\0', "root", "dir", {},
                            "the directory of the run directories, "
                            "<dir>/<scene>/<settings> (default: renders)"),
    umbra::cli::FlagOption('\0', "overwrite",
                           "delete everything in the run directory first"),
    umbra::cli::FlagOption('\0', "stats",
                           "also write each frame's figures to stats.jsonl "
                           "in the run directory"),
    umbra::cli::FlagOption('\0', "no-checkpoint",
                           "write no checkpoint of the frame in progress"),
    umbra::cli::ValueOption('\0', "checkpoint-interval", "duration", {},
                            "how often to write the checkpoint: 90s, 10m, "
                            "2h (default: 10m)"),
    kClusterOption,
    kInterfaceOption,
    kPortOption,
    kHelpOption,
};

// The options of `umbra encode`; --root is checked by ParseEncode, --layer
// by movie::ReadSequence.
constexpr std::array<OptionSpec, 5> kEncodeOptions = {
    umbra::cli::ValueOption('\0', "settings", "prim", {},
                            "the RenderSettings prim the run rendered with "
                            "(default: the stage's)"),
    umbra::cli::ValueOption('\0', "root", "dir", {},
                            "the directory of the run directories, "
                            "<dir>/<scene>/<settings> (default: renders)"),
    umbra::cli::FlagOption('\0', "overwrite",
                           "encode a movie again when it exists"),
    umbra::cli::ValueOption('\0', "layer", "name", {},
                            "the layer the movies show (default: the "
                            "denoised var, or the color var without "
                            "one)"),
    kHelpOption,
};

// The options of `umbra worker`; --devices is checked by ResolveDevices.
constexpr std::array<OptionSpec, 4> kWorkerOptions = {
    umbra::cli::ValueOption('\0', "cluster", "name", {},
                            "the cluster whose coordinator to render for "
                            "(required)"),
    umbra::cli::ValueOption('\0', "devices", "list", {},
                            "the devices to render on (default: all)"),
    kInterfaceOption,
    kHelpOption,
};

// The options of `umbra version`.
constexpr std::array<OptionSpec, 2> kVersionOptions = {
    umbra::cli::FlagOption('\0', "build-options", "also show build options"),
    kHelpOption,
};

// umbra's commands, in the order its help lists them.
constexpr std::array<CommandSpec, 6> kCommands = {
    CommandSpec{
        .name = "devices",
        .summary = "List the devices umbra can render on",
        .options = kHelpOnly,
        .arguments = {},
    },
    CommandSpec{
        .name = "render",
        .summary = "Render a scene on the chosen devices",
        .options = kRenderOptions,
        .arguments = "<scene>",
    },
    CommandSpec{
        .name = "encode",
        .summary = "Encode the frames of a run into HDR10 AV1 movies",
        .options = kEncodeOptions,
        .arguments = "<scene>",
    },
    CommandSpec{
        .name = "worker",
        .summary = "Render for the coordinator of a cluster",
        .options = kWorkerOptions,
        .arguments = {},
    },
    CommandSpec{
        .name = "version",
        .summary = "Display version information",
        .options = kVersionOptions,
        .arguments = {},
    },
    CommandSpec{
        .name = "help",
        .summary = "Display help information about umbra",
        .options = kHelpOnly,
        .arguments = "[<command>]",
    },
};

// The help of umbra: its usage and commands, then how to choose its
// diagnostics.
std::string ProgramHelp() {
  return umbra::cli::FormatHelp(kProgram, kCommands) +
         "\nUMBRA_LOG shows debug or trace messages, of every component "
         "(debug) or one\n(gpu=trace), on stderr or in a file "
         "(gpu=trace:/tmp/gpu.log). -q shows\nerrors only.\n";
}

// The value of an environment variable, or empty when it is unset.
std::string_view Environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read at startup, before threads.
  const char* value = std::getenv(name);
  return value == nullptr ? std::string_view() : std::string_view(value);
}

// The filter of -q and UMBRA_LOG: info and warnings, unless -q hides them,
// and the debug and trace messages UMBRA_LOG enables.
std::expected<LogFilter, Error> LoggingFilter(const ParsedCommand& global) {
  const LogFilter base(global.Count("quiet") > 0 ? LogLevel::kError
                                                 : LogLevel::kInfo);
  return umbra::core::ParseLogFilter(Environment("UMBRA_LOG"), base);
}

// Whether `filter` asks for trace messages from any component.
bool HasTraceThreshold(const LogFilter& filter) {
  for (std::size_t index = 0; index < umbra::core::kLogComponentCount;
       ++index) {
    if (filter.threshold(static_cast<umbra::core::LogComponent>(index)) ==
        LogLevel::kTrace) {
      return true;
    }
  }
  return false;
}

// Configures diagnostics and progress from the global options.
std::expected<void, Error> ConfigureLogging(const ParsedCommand& global) {
  const auto filter = LoggingFilter(global);
  if (!filter.has_value()) {
    return std::unexpected(filter.error());
  }
  if (auto configured = umbra::core::ConfigureLogging(*filter);
      !configured.has_value()) {
    return configured;
  }
  umbra::core::ConfigureProgress(global.Count("quiet") > 0
                                     ? umbra::core::ProgressDisplay::kHidden
                                     : umbra::core::ProgressDisplay::kShown);
  if (HasTraceThreshold(*filter) && !umbra::core::IsTraceCompiled()) {
    UMBRA_LOG_WARNING(kCore,
                      "trace messages exist in debug builds only; this is a "
                      "release build");
  }
  return {};
}

// The commit umbra was built from, abbreviated to 12 hex digits, with
// "-dirty" kept; empty when unknown.
std::string ShortCommit(std::string_view commit) {
  constexpr std::size_t kShortLength = 12;
  constexpr std::string_view kDirty = "-dirty";
  if (commit == "unknown" || commit.empty()) {
    return {};
  }
  const std::string_view suffix =
      commit.ends_with(kDirty) ? kDirty : std::string_view();
  return std::string(commit.substr(0, kShortLength)) + std::string(suffix);
}

// `umbra --version` and `umbra version`: the version, and with
// --build-options how umbra was built.
void PrintVersion(const ParsedCommand& version) {
  std::println("umbra version {}", umbra::core::Version());
  if (version.Count("build-options") == 0) {
    return;
  }
  const umbra::core::BuildInfo build = umbra::core::GetBuildInfo();
  std::println("cpu: {}", build.arch);
  const std::string commit = ShortCommit(build.commit);
  if (commit.empty()) {
    std::println("no commit associated with this build");
  } else {
    std::println("built from commit: {}", commit);
  }
  std::println("build type: {}", build.build_type);
  std::println("compiler: {}", build.compiler);
}

// Initializes the libraries umbra uses, in order, once diagnostics are
// configured, so that their messages reach umbra's log
// (docs/adr/0002-cli-diagnostics-on-stderr.md).
std::expected<void, Error> InitializeLibraries() {
  return umbra::ext::ocio::Initialize()
      .and_then(umbra::ext::oiio::Initialize)
      .and_then(umbra::ext::oidn::Initialize)
      .and_then(umbra::ext::openvdb::Initialize)
      .and_then(umbra::ext::opensubdiv::Initialize)
      .and_then(umbra::ext::embree::Initialize)
      .and_then(umbra::ext::usd::Initialize)
      .and_then(umbra::ext::osl::Initialize)
      .and_then(umbra::ext::ffmpeg::Initialize);
}

// Reports a usage error and returns its exit code.
int UsageError(const Error& error) {
  umbra::core::Log(LogLevel::kError, umbra::core::LogComponent::kCore,
                   error.message());
  return kExitUsage;
}

// Reports the failure umbra gives up on, as "fatal:", and returns its
// exit code.
int Failure(const Error& error) {
  umbra::core::Log(LogLevel::kFatal, umbra::core::LogComponent::kCore,
                   error.message());
  return kExitFailure;
}

// `umbra devices`: the devices and their hardware, on stdout.
int ListDevices() {
  const auto hardware = umbra::devices::ReadHardware();
  if (!hardware.has_value()) {
    return Failure(hardware.error());
  }
  std::print("{}", umbra::devices::FormatHardware(*hardware));
  return kExitSuccess;
}

// The block a render starts with, on stderr: umbra's version and build, and
// the devices it renders on. -q hides it.
void PrintRenderBlock(const umbra::devices::Hardware& hardware,
                      std::span<const umbra::devices::RenderDevice> chosen) {
  const umbra::core::BuildInfo build = umbra::core::GetBuildInfo();
  std::print(stderr, "umbra version {} ({}, {})\n{}", umbra::core::Version(),
             build.build_type, build.arch,
             umbra::devices::FormatRenderDevices(hardware, chosen));
}

// The cluster a render coordinates, or a worker works for, and where.
struct ClusterOptions {
  // The cluster's name, of --cluster, which CheckClusterName accepts; none
  // for a render of the machine's own devices alone. Viewing argv.
  std::optional<std::string_view> cluster;
  // The network interface of --interface, or none for every interface with
  // multicast. Viewing argv.
  std::optional<std::string_view> interface;
  // The TCP port of --port, from 1 to 65535, that the coordinator listens
  // on, or none for one the system chooses.
  std::optional<std::uint16_t> port;
};

// The --cluster, --interface and --port of `command`. Fails when the name is
// no cluster's, --interface or --port comes without --cluster, or the port
// is out of range.
std::expected<ClusterOptions, Error> ParseClusterOptions(
    const ParsedCommand& command) {
  ClusterOptions options;
  if (command.Count("cluster") > 0) {
    const std::string_view name = command.Value("cluster");
    if (auto checked = umbra::discovery::CheckClusterName(name);
        !checked.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("{}: --cluster: {}", command.name(),
                            checked.error().message())));
    }
    options.cluster = name;
  }
  if (command.Count("interface") > 0) {
    if (!options.cluster.has_value()) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("{}: --interface needs --cluster", command.name())));
    }
    options.interface = command.Value("interface");
  }
  if (command.Count("port") > 0) {
    if (!options.cluster.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("{}: --port needs --cluster", command.name())));
    }
    auto port = umbra::cli::ParsePort(command.Value("port"), "--port");
    if (!port.has_value()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("{}: {}", command.name(), port.error().message())));
    }
    options.port = *port;
  }
  return options;
}

// Whether a render writes the report of --stats.
enum class Report : std::uint8_t {
  // No report file is opened or written.
  kNone,
  // stats.jsonl in the run directory.
  kStats,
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
  // Whether --stats asks for the report.
  Report report = Report::kNone;
  // How often it writes its checkpoint, of --checkpoint-interval; none for
  // --no-checkpoint.
  std::optional<std::chrono::seconds> checkpoint_interval =
      umbra::kDefaultCheckpointInterval;
  // The cluster it coordinates, if any.
  ClusterOptions cluster;
};

// The scene `command`, `render` or `encode`, works on: its one argument.
std::expected<std::string_view, Error> SceneOf(const ParsedCommand& command) {
  const auto scenes = command.arguments();
  if (scenes.size() != 1) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        scenes.empty()
            ? std::format("missing the scene; see 'umbra {} -h'",
                          command.name())
            : std::format("umbra {} takes one scene, not {}; see 'umbra {} "
                          "-h'",
                          command.name(), scenes.size(), command.name())));
  }
  return scenes.front();
}

// The tev of `render`'s --display, if it has one.
std::expected<std::optional<umbra::TevAddress>, Error> DisplayOf(
    const ParsedCommand& render) {
  if (render.Count("display") == 0) {
    return std::nullopt;
  }
  return umbra::ParseDisplay(render.Value("display"));
}

// Reads `render`'s --frames and --step into `request`. Fails when either is
// malformed, or they give more frames than one process renders.
std::expected<void, Error> ParseFrameOptions(const ParsedCommand& render,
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

// Checks `request`'s run directory root, and reads `render`'s
// --no-checkpoint and --checkpoint-interval into it. Fails when the root is
// empty, or the interval is malformed or given with --no-checkpoint.
std::expected<void, Error> ParseRunOptions(const ParsedCommand& render,
                                           RenderRequest& request) {
  if (request.root.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "render: --root needs a directory"));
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
std::expected<RenderRequest, Error> ParseRender(const ParsedCommand& render) {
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

// Renders `frame` in `session`, writes its products, each by WritePhase,
// keeps the figures of the checkpoints written meanwhile, if any, ends the
// frame and writes its line to `report`, if any. Writes nothing when the
// run was asked to stop before the frame rendered whole.
std::expected<umbra::delegate::FrameEnd, Error> RenderAndWrite(
    umbra::delegate::Session& session, std::optional<double> frame,
    umbra::Checkpoints* UMBRA_NULLABLE checkpoints,
    RunReport* UMBRA_NULLABLE report) {
  const auto rendered = session.RenderFrame(frame);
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

// Starts the run of `plan` in its run directory, once nothing but its
// frames is left to fail: creates the directory, or empties it for
// --overwrite (`overwrite`), and opens the report of --stats in it, if
// `plan` has one. Reports its error and gives its exit code when it fails:
// a usage error when the directory has gained files since the plan
// checked it, without --overwrite; a failure when it cannot be used or the
// report cannot be opened, after the directory was emptied. Gives the
// report, or none without --stats.
std::expected<std::optional<RunReport>, int> StartRun(
    const RunPlan& plan, umbra::Overwrite overwrite) {
  const std::filesystem::path directory(plan.options.directory);
  if (auto prepared = umbra::PrepareRunDirectory(directory, overwrite);
      !prepared.has_value()) {
    return std::unexpected(prepared.error().code() ==
                                   ErrorCode::kInvalidArgument
                               ? UsageError(prepared.error())
                               : Failure(prepared.error()));
  }
  if (!plan.report.has_value()) {
    return std::nullopt;
  }
  auto file =
      umbra::StatsReport::Open((directory / umbra::kStatsFile).string());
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
// `session`: umbra's version and commit, the scene, the settings and a
// digest of each of the stage's layers. Fails when a layer cannot be read.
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
      .scene = std::string(request.scene),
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

// The checkpoints of a render of `request`, whose plan is `plan`, in
// `session`, written to `path`: none with --no-checkpoint. Fails as
// CheckpointIdentityOf does.
std::expected<std::unique_ptr<umbra::Checkpoints>, Error> StartCheckpoints(
    const RenderRequest& request, const RunPlan& plan,
    umbra::delegate::Session& session, const std::string& path) {
  if (!request.checkpoint_interval.has_value()) {
    return nullptr;
  }
  auto identity = CheckpointIdentityOf(request, plan, session);
  if (!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  return std::make_unique<umbra::Checkpoints>(
      session, path, *std::move(identity), *request.checkpoint_interval);
}

// Renders and writes `frames` in `session`, as RenderAndWrite does, keeping
// `checkpoints`, if any, on the frame in progress, until one fails, or the
// run is asked to stop. Gives how the last frame ended.
std::expected<umbra::delegate::FrameEnd, Error> RenderEach(
    umbra::delegate::Session& session, const umbra::Frames& frames,
    umbra::Checkpoints* UMBRA_NULLABLE checkpoints,
    RunReport* UMBRA_NULLABLE report) {
  auto last = umbra::delegate::FrameEnd::kRendered;
  for (std::uint64_t index = 0;
       index < frames.count() && last == umbra::delegate::FrameEnd::kRendered;
       ++index) {
    if (checkpoints != nullptr) {
      checkpoints->SetFrame(frames.At(index));
    }
    const auto rendered =
        RenderAndWrite(session, frames.At(index), checkpoints, report);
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
  auto report = StartRun(plan, request.overwrite);
  if (!report.has_value()) {
    return report.error();
  }
  if (auto handled = HandleRunSignals(); !handled.has_value()) {
    return Failure(handled.error());
  }
  const std::string checkpoint =
      (std::filesystem::path(plan.options.directory) / umbra::kCheckpointFile)
          .string();
  // Stopped, as declared after the session, before it is destroyed.
  const auto checkpoints =
      StartCheckpoints(request, plan, **session, checkpoint);
  if (!checkpoints.has_value()) {
    return Failure(checkpoints.error());
  }
  WarnOfRate(**session, plan.frames);
  const auto last = RenderEach(**session, plan.frames, checkpoints->get(),
                               report->has_value() ? &**report : nullptr);
  if (!last.has_value()) {
    return Failure(last.error());
  }
  return EndRun(**session, *last, checkpoints->get(), checkpoint);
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
// token, or its run directory holds files and --overwrite is not given; a
// failure when the scene cannot be read, its frames are invalid, or the
// run directory cannot be used.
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
  if (auto checked = umbra::CheckRunDirectory(directory, request.overwrite);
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

// `umbra render`: resolves the devices, plans the run, shows the devices,
// claims its cluster, if any, renders each frame of the scene on them and
// writes its products, and its report, if any, in the run directory.
int Render(const ParsedCommand& global, const RenderRequest& request) {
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

// What `umbra encode` encodes: the run of its scene, and how.
struct EncodeRequest {
  // The path of the USD file the run rendered, as given; viewing argv.
  std::string_view scene;
  // The RenderSettings prim of --settings, or the stage's.
  umbra::delegate::LoadOptions options;
  // The root of the run directories, of --root, or kDefaultRoot; viewing
  // argv or static.
  std::string_view root = umbra::kDefaultRoot;
  // Whether --overwrite encodes a movie again when it exists.
  umbra::Overwrite overwrite = umbra::Overwrite::kNo;
  // The layer of --layer, or empty for the default; viewing argv.
  std::string_view layer;
};

// The scene and options of `umbra encode`: exactly one scene.
std::expected<EncodeRequest, Error> ParseEncode(const ParsedCommand& encode) {
  const auto scene = SceneOf(encode);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  EncodeRequest request{
      .scene = *scene,
      .options =
          {
              .settings = std::string(encode.Value("settings")),
              .directory = {},
          },
      .root =
          encode.Count("root") > 0 ? encode.Value("root") : umbra::kDefaultRoot,
      .overwrite = encode.Count("overwrite") > 0 ? umbra::Overwrite::kYes
                                                 : umbra::Overwrite::kNo,
      .layer = encode.Value("layer"),
  };
  if (request.root.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "encode: --root needs a directory"));
  }
  if (encode.Count("layer") > 0 && request.layer.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "encode: --layer needs a name"));
  }
  return request;
}

// Reports `error` as a usage error when it is kInvalidArgument and as a
// failure otherwise, and gives its exit code.
int Refused(const Error& error) {
  return error.code() == ErrorCode::kInvalidArgument ? UsageError(error)
                                                     : Failure(error);
}

// A frame rate as a movie's summary shows it: "24", or "24000/1001".
std::string RateText(umbra::ext::ffmpeg::Rational rate) {
  return rate.denominator == 1
             ? std::format("{}", rate.numerator)
             : std::format("{}/{}", rate.numerator, rate.denominator);
}

// The line that ends the encoding of `sequence` into `file`, on stderr.
void LogEncoded(const std::filesystem::path& file,
                const umbra::movie::Sequence& sequence,
                const umbra::movie::Encoded& encoded) {
  UMBRA_LOG_INFO(
      kFfmpeg,
      "Encoded {} in {}: {} frames of {} at {} fps, {}×{}, MaxCLL {} cd/m², "
      "MaxFALL {} cd/m², {}",
      file.string(), umbra::core::FormatDuration(encoded.time),
      umbra::core::FormatCount(encoded.written.pictures), sequence.layer,
      RateText(sequence.frame_rate), sequence.size.at(0), sequence.size.at(1),
      encoded.light_level.max_content_light_level,
      encoded.light_level.max_frame_average_light_level,
      umbra::core::FormatBytes(encoded.written.bytes));
}

// The sequences of `movies`, each checked by movie::ReadSequence with
// `layer`, or, when it is empty, the movie's own default layer. Fails
// naming the product whose frames are refused, or that has no default
// layer.
std::expected<std::vector<umbra::movie::Sequence>, Error> ReadSequences(
    std::span<const umbra::PlannedMovie> movies, std::string_view layer) {
  std::vector<umbra::movie::Sequence> sequences;
  for (const umbra::PlannedMovie& movie : movies) {
    const std::string_view shown = layer.empty() ? movie.layer : layer;
    if (shown.empty()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("encode: {} has neither a denoised nor a color "
                            "var; choose its layer with --layer",
                            movie.product)));
    }
    auto sequence = umbra::movie::ReadSequence(movie.frames, shown);
    if (!sequence.has_value()) {
      return std::unexpected(Error(sequence.error().code(),
                                   std::format("encode: {}: {}", movie.product,
                                               sequence.error().message())));
    }
    sequences.push_back(std::move(*sequence));
  }
  return sequences;
}

// The movies `umbra encode` makes, checked: each product's movie and the
// sequence of its frames, in the same order.
struct EncodePlan {
  // The movies, with their products' frames.
  std::vector<umbra::PlannedMovie> movies;
  // The sequence of each movie's frames.
  std::vector<umbra::movie::Sequence> sequences;
};

// The plan of `request`: reads the scene's render settings, finds its run
// directory and each product's frames there, and checks all of them before
// anything is encoded. Reports its error and gives its exit code when it
// fails: a usage error for a run or frames it refuses, a failure when the
// scene or a file cannot be read.
std::expected<EncodePlan, int> PlanEncode(const EncodeRequest& request) {
  const auto plan =
      umbra::delegate::ReadRenderPlan(request.scene, request.options);
  if (!plan.has_value()) {
    return std::unexpected(Failure(plan.error()));
  }
  const std::filesystem::path directory =
      umbra::RunDirectory(request.root, request.scene, plan->settings);
  if (auto completed = umbra::CheckCompletedRun(directory, request.root);
      !completed.has_value()) {
    return std::unexpected(Refused(completed.error()));
  }
  auto movies =
      umbra::PlanMovies(*plan, request.scene, directory, request.overwrite);
  if (!movies.has_value()) {
    return std::unexpected(Refused(movies.error()));
  }
  auto sequences = ReadSequences(*movies, request.layer);
  if (!sequences.has_value()) {
    return std::unexpected(Refused(sequences.error()));
  }
  return EncodePlan{
      .movies = std::move(*movies),
      .sequences = std::move(*sequences),
  };
}

// `umbra encode`: plans its movies, then encodes each, ending with its
// summary line.
int Encode(const ParsedCommand& command) {
  const auto request = ParseEncode(command);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto plan = PlanEncode(*request);
  if (!plan.has_value()) {
    return plan.error();
  }
  for (const auto& [movie, sequence] :
       std::views::zip(plan->movies, plan->sequences)) {
    const auto encoded = umbra::movie::Encode(sequence, movie.file.string());
    if (!encoded.has_value()) {
      return Failure(encoded.error());
    }
    LogEncoded(movie.file, sequence, *encoded);
  }
  return kExitSuccess;
}

// Set by SIGINT and SIGTERM, which stop a worker; read by its search and
// by its service of a run, which then leaves the run cleanly. A signal
// handler reaches nothing but a global.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
volatile std::sig_atomic_t stop_requested = 0;

// The handler of SIGINT and SIGTERM: asks the worker to stop.
extern "C" void RequestStop(int /*signal*/) { stop_requested = 1; }

// Has SIGINT and SIGTERM stop the worker, once each: a second one, while
// it leaves a run, ends it at once, as the default action does. Without
// SA_RESTART, a signal interrupts the search's wait, which then sees the
// request. Fails with kUnavailable when the system refuses a handler.
std::expected<void, Error> HandleStopSignals() {
  struct sigaction action{};
  action.sa_handler = RequestStop;
  sigemptyset(&action.sa_mask);
  action.sa_flags = static_cast<int>(SA_RESETHAND);
  if (sigaction(SIGINT, &action, nullptr) != 0 ||
      sigaction(SIGTERM, &action, nullptr) != 0) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot handle SIGINT and SIGTERM: {}",
                          std::system_category().message(errno))));
  }
  return {};
}

// The search for the coordinator of `cluster` on `interface`, or on every
// interface with multicast, with SIGINT and SIGTERM handled. Fails when no
// socket opens or a handler is refused.
std::expected<umbra::discovery::Finder, Error> OpenFinder(
    std::string_view cluster, std::optional<std::string_view> interface) {
  auto sockets = umbra::ext::mdns::OpenSockets(interface);
  if (!sockets.has_value()) {
    return std::unexpected(sockets.error());
  }
  auto finder = umbra::discovery::Finder::Create(
      std::move(*sockets), cluster, umbra::cluster::kProtocolVersion);
  if (!finder.has_value()) {
    return std::unexpected(finder.error());
  }
  if (auto handled = HandleStopSignals(); !handled.has_value()) {
    return std::unexpected(handled.error());
  }
  return finder;
}

// Connects to `coordinator`, which `finder` found, and serves its run on
// the devices of `chosen`, created for it, from `host`: destroying them as
// the run ends frees their render data. Tells `finder` how it went. Fails
// only when the devices cannot be created.
std::expected<void, Error> ServeCoordinator(
    const umbra::discovery::Coordinator& coordinator,
    std::span<const umbra::devices::RenderDevice> chosen, std::string_view host,
    umbra::discovery::Finder& finder) {
  umbra::cluster::TcpDialer dialer;
  auto link = dialer.Connect(
      {.address = coordinator.address.octets, .port = coordinator.port});
  if (!link.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "Cannot join {}: {}",
                      umbra::discovery::Describe(coordinator),
                      link.error().message());
    finder.Failed();
    return {};
  }
  finder.Joined(coordinator);
  UMBRA_LOG_INFO(kCluster, "Joined {} as worker {}",
                 umbra::discovery::Describe(coordinator), link->session);
  {
    const auto created = umbra::devices::CreateDevices(chosen);
    if (!created.has_value()) {
      return std::unexpected(created.error());
    }
    switch (umbra::remote::Serve(*link, created->devices, host,
                                 [] { return stop_requested != 0; })) {
      case umbra::remote::ServiceEnd::kRunEnded:
        UMBRA_LOG_INFO(kCluster, "The run of {} ended",
                       umbra::discovery::Describe(coordinator));
        break;
      case umbra::remote::ServiceEnd::kCoordinatorLost:
        UMBRA_LOG_WARNING(kCluster, "Lost {} before its run ended",
                          umbra::discovery::Describe(coordinator));
        break;
      case umbra::remote::ServiceEnd::kLeft:
        UMBRA_LOG_INFO(kCluster, "Left the run of {}",
                       umbra::discovery::Describe(coordinator));
        break;
    }
  }
  finder.Left();
  return {};
}

// The devices `worker`'s --devices names, all by default. Fails with a
// usage error, kInvalidArgument, for a name that is no device, or for
// none: a worker renders on devices of its own.
std::expected<std::vector<umbra::devices::RenderDevice>, Error> WorkerDevices(
    const ParsedCommand& worker) {
  const auto hardware = umbra::devices::ReadHardware();
  if (!hardware.has_value()) {
    return std::unexpected(hardware.error());
  }
  auto chosen = umbra::devices::ResolveDevices(
      worker.Value("devices"), umbra::devices::RenderDevices(*hardware));
  if (chosen.has_value() && chosen->empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              "worker: --devices=none leaves the worker nothing to render on"));
  }
  return chosen;
}

// Searches with `finder` for each coordinator in turn, and serves its run
// on the devices of `chosen`, from `host`, until SIGINT or SIGTERM. Fails
// when the search fails or the devices cannot be created.
std::expected<void, Error> ServeCoordinators(
    umbra::discovery::Finder& finder,
    std::span<const umbra::devices::RenderDevice> chosen,
    std::string_view host) {
  while (stop_requested == 0) {
    const auto found = finder.Next([] { return stop_requested != 0; });
    if (!found.has_value()) {
      return std::unexpected(found.error());
    }
    if (!found->has_value()) {
      return {};
    }
    if (auto served = ServeCoordinator(**found, chosen, host, finder);
        !served.has_value()) {
      return served;
    }
  }
  return {};
}

// `umbra worker`: renders for the coordinator of its cluster on its devices,
// from one coordinator to the next, until SIGINT or SIGTERM: it searches for
// the coordinator, joins it and serves its run, saying on stderr when it
// finds one, joins it, and when the run ends or the coordinator is gone,
// then searches for the next.
int Worker(const ParsedCommand& worker) {
  const auto options = ParseClusterOptions(worker);
  if (!options.has_value()) {
    return UsageError(options.error());
  }
  if (!options->cluster.has_value()) {
    return UsageError(Error(ErrorCode::kInvalidArgument,
                            "worker: missing --cluster=<name>; see 'umbra "
                            "worker -h'"));
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto chosen = WorkerDevices(worker);
  if (!chosen.has_value()) {
    return chosen.error().code() == ErrorCode::kInvalidArgument
               ? UsageError(chosen.error())
               : Failure(chosen.error());
  }
  const auto host = umbra::discovery::HostLabel();
  if (!host.has_value()) {
    return Failure(host.error());
  }
  auto finder = OpenFinder(*options->cluster, options->interface);
  if (!finder.has_value()) {
    return Failure(finder.error());
  }
  UMBRA_LOG_INFO(kCluster, "Looking for the coordinator of cluster '{}'",
                 *options->cluster);
  if (auto served = ServeCoordinators(*finder, *chosen, *host);
      !served.has_value()) {
    return Failure(served.error());
  }
  return kExitSuccess;
}

// `umbra help [<command>]`: the help of umbra, or of a command.
int Help(const ParsedCommand& help) {
  if (help.arguments().empty()) {
    std::print("{}", ProgramHelp());
    return kExitSuccess;
  }
  const std::string_view name = help.arguments().front();
  const auto* const command =
      std::ranges::find(kCommands, name, &CommandSpec::name);
  if (command == kCommands.end()) {
    return UsageError(umbra::cli::NotACommand(kProgram, name));
  }
  std::print("{}", umbra::cli::FormatCommandHelp(kProgram, *command));
  return kExitSuccess;
}

// Runs a command that works on the hardware, once its arguments are checked
// and the libraries are initialized.
int RunOnHardware(const ParsedCommand& global, const ParsedCommand& command) {
  // The render's options are checked before the libraries are initialized,
  // which takes a while.
  std::optional<RenderRequest> request;
  if (command.name() == "render") {
    auto parsed = ParseRender(command);
    if (!parsed.has_value()) {
      return UsageError(parsed.error());
    }
    request = std::move(*parsed);
  }
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  if (request.has_value()) {
    return Render(global, *request);
  }
  return ListDevices();
}

// Runs the command, or shows its help when -h is given.
int Run(const ParsedCommand& global, const ParsedCommand& command) {
  if (command.Count("help") > 0) {
    const auto* const spec =
        std::ranges::find(kCommands, command.name(), &CommandSpec::name);
    std::print("{}", umbra::cli::FormatCommandHelp(kProgram, *spec));
    return kExitSuccess;
  }
  if (command.name() == "help") {
    return Help(command);
  }
  if (command.name() == "version") {
    PrintVersion(command);
    return kExitSuccess;
  }
  if (command.name() == "worker") {
    return Worker(command);
  }
  if (command.name() == "encode") {
    return Encode(command);
  }
  return RunOnHardware(global, command);
}

}  // namespace

int main(int argc, char** argv) {
  // FTZ and DAZ on the main thread, before it computes anything.
  umbra::core::ConfigureThreadFloatingPoint();

  // SAFETY: the C runtime passes argc arguments in argv.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<const char* const> args(argv, static_cast<std::size_t>(argc));
  UMBRA_UNSAFE_BUFFER_END
  const auto command_line =
      umbra::cli::Parse(kProgram, kCommands, args.subspan(1));
  if (!command_line.has_value()) {
    return UsageError(command_line.error());
  }
  const ParsedCommand& global = command_line->global;
  if (auto configured = ConfigureLogging(global); !configured.has_value()) {
    // A bad UMBRA_LOG or flag is a usage error; a log file that cannot be
    // opened is a failure.
    return configured.error().code() == ErrorCode::kInvalidArgument
               ? UsageError(configured.error())
               : Failure(configured.error());
  }
  if (global.Count("help") > 0) {
    std::print("{}", ProgramHelp());
    return kExitSuccess;
  }
  if (global.Count("version") > 0) {
    PrintVersion(global);
    return kExitSuccess;
  }
  if (!command_line->command.has_value()) {
    // The help, and a failure, since there was nothing to do.
    if (global.Count("quiet") == 0) {
      std::print("{}", ProgramHelp());
    }
    return kExitFailure;
  }
  return Run(global, *command_line->command);
}
