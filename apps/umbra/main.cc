// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The umbra program: what happens from its start to the run of a command.
//
// The command line has this shape:
//
//   umbra [--version] [-h | --help] [-q | --quiet] <command> [<args>]
//
// Each command has its own file in apps/umbra/commands/, with its options, its
// help and its run:
//
//   command              what it does                           file
//   devices              lists the devices to render on         list_devices.h
//   render               renders a scene                        render.h
//   check                checks that a frame fits the devices   check.h
//   stats                shows the figures of a scene's runs    stats.h
//   denoise              denoises the frames of a scene         denoise.h
//   encode               makes movies of a scene's frames       encode.h
//   join                 renders for a cluster                  join.h
//   version, --version   shows the version                      version.h
//   help, -h             shows the help                         help.h
//   completion           prints the completion script of bash   completion.h
//
// commands/command.h holds what the commands share, the exit statuses included.
// program.h puts their tables together, and command_line.h parses the command
// line. Without a command, umbra shows its help and fails. With -q, it fails
// without the help.
//
// Where the output goes. Results, such as a list of devices, go to stdout.
// Diagnostics, the messages about the work, go to stderr
// (docs/adr/0002-cli-diagnostics-on-stderr.md). umbra shows errors, warnings
// and info, and -q shows errors only. The variable UMBRA_LOG adds the debug and
// trace messages, on stderr or in a file. The progress of a render goes to
// stderr too, and -q hides it. The libraries of umbra hand their messages to
// base, and this program presents them (log_output.h, progress_output.h).
//
// The order matters, because each step serves those after it. An error of the
// command line shows only once the log works. A crash is reported only once its
// handler is there:
//
// 1. Configure the main thread as every umbra thread is configured, before it
//    computes (include/umbra/base/thread/thread_setup.h). Subnormals, the
//    numbers closest to zero, become zero, and the thread has a stack of its
//    own for a crash. Then show the log at its default settings, so that an
//    error of the command line shows.
// 2. Parse the command line against the tables (program.h). A malformed command
//    line is a usage error.
// 3. Configure the log and the progress from -q and UMBRA_LOG. Every later
//    message is filtered, those of the libraries included. On a terminal, the
//    progress also shows the machine's figures under a phase's line. The
//    machine module samples the machine, and the transport module sums the
//    connections of the process
//    (docs/adr/0074-the-progress-shows-the-machines-io.md).
// 4. Install the handlers of the diagnostic signals:
//    a. The crash report (crash_report.h). When umbra crashes, it writes the
//       signal and the stack to stderr. Then the signal ends umbra as it would
//       without the report.
//    b. The thread stacks (thread_stacks.h). SIGUSR1 writes where every thread
//       is, and umbra carries on. SIGQUIT (Ctrl-\) writes the same and ends
//       umbra.
// 5. Answer --help, --version, `help`, `version`, `completion`, `stats` and a
//    command's -h. These touch no hardware, and need no check of the
//    environment. Only `stats` may initialize the libraries, to read a stage's
//    render settings.
// 6. For a command that does work, check that the environment holds
//    USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1. With it, OpenUSD gives an
//    object that a scene places many times the same name in every process of a
//    cluster. Without it, umbra stops with a usage error (Determinism in
//    docs/architecture.md).
// 7. Have each thread of oneTBB, the thread pool, set up and named as it comes
//    to help the main thread, which starts oneTBB. Then run the command, and
//    exit with its status. The command initializes the libraries it needs once
//    its options are checked. `umbra render` starts oneTBB itself, in each of
//    its two processes, since it forks its render node before anything starts a
//    thread (render.h).

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>

#include "command_line.h"
#include "commands/check.h"
#include "commands/command.h"
#include "commands/completion.h"
#include "commands/denoise.h"
#include "commands/encode.h"
#include "commands/help.h"
#include "commands/join.h"
#include "commands/list_devices.h"
#include "commands/render.h"
#include "commands/stats.h"
#include "commands/version.h"
#include "crash_report.h"
#include "log_output.h"
#include "program.h"
#include "progress_output.h"
#include "thread_stacks.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/network/discovery/cluster.h"
#include "umbra/network/transport/connection.h"

namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::diagnostic::LogLevel;
using ::umbra::cli::CommandSpec;
using ::umbra::cli::ParsedCommand;
using ::umbra::commands::kCommands;
using ::umbra::commands::kProgram;
using ::umbra::diagnostics::LogSettings;

// The value of an environment variable, or empty when it is unset.
std::string_view Environment(const char* const name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read at startup, before threads.
  const char* const value = std::getenv(name);
  return value == nullptr ? std::string_view() : std::string_view(value);
}

// The log settings of -q and UMBRA_LOG. They show info and warnings unless
// -q hides them, and the debug and trace messages that UMBRA_LOG enables.
std::expected<LogSettings, Error> LoggingSettings(const ParsedCommand& global) {
  const LogSettings base(global.Count("quiet") > 0 ? LogLevel::kError
                                                   : LogLevel::kInfo);
  return umbra::diagnostics::ParseLogSettings(Environment("UMBRA_LOG"), base);
}

// Whether `settings` ask for trace messages from any component.
bool HasTraceThreshold(const LogSettings& settings) {
  for (std::size_t index = 0;
       index < umbra::base::diagnostic::kLogComponentCount; ++index) {
    if (settings.filter().threshold(
            static_cast<umbra::base::diagnostic::LogComponent>(index)) ==
        LogLevel::kTrace) {
      return true;
    }
  }
  return false;
}

// Reads the machine's counters for the lines under a phase's line. The
// connections' counters are the sums over this process's connections: to its
// render nodes, the forked one included, or to its coordinator node. The render
// devices are those on the board: every render node's for the coordinator node,
// and its own for a render node. The render nodes' sampled waits are those
// their heartbeats carried: none on a render node. The host is the name a
// render node of this machine takes, which picks the machine's GPU devices
// and render nodes among them.
umbra::base::machine::MachineSample ReadMachine() {
  // The sampler finds its files at the first read, on the progress's
  // thread.
  static const umbra::base::machine::MachineSampler kSampler;
  static const umbra::base::identity::HostName kHost =
      umbra::network::discovery::HostLabel().value_or(
          umbra::base::identity::HostName());
  umbra::base::machine::MachineSample sample = kSampler.Sample();
  const umbra::network::transport::ProcessLinkFigures link =
      umbra::network::transport::ReadProcessLinkFigures();
  sample.cluster_link = {
      .in = link.received_bytes,
      .out = link.sent_bytes,
      .blocked = std::chrono::duration_cast<std::chrono::microseconds>(
          link.send_stalled),
      .sampled_blocked = std::nullopt,
  };
  sample.devices = umbra::base::machine::ReadLiveDevices();
  sample.host = kHost;
  sample.node_waits = umbra::base::machine::ReadLiveWaits();
  return sample;
}

// Configures diagnostics and progress from the global options.
std::expected<void, Error> ConfigureLogging(const ParsedCommand& global) {
  const auto settings = LoggingSettings(global);
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  if (auto configured = umbra::diagnostics::ConfigureLogging(*settings);
      !configured.has_value()) {
    return configured;
  }
  umbra::diagnostics::ConfigureProgress(
      global.Count("quiet") > 0 ? umbra::diagnostics::ProgressDisplay::kHidden
                                : umbra::diagnostics::ProgressDisplay::kShown,
      &ReadMachine);
  if (HasTraceThreshold(*settings) &&
      !umbra::base::diagnostic::IsTraceCompiled()) {
    UMBRA_LOG_WARNING(kCore,
                      "trace messages exist in debug builds only; this is a "
                      "release build");
  }
  return {};
}

// Installs the crash report and the thread stacks before any command runs,
// so that they cover every command. Warns when it cannot install one.
void InstallDiagnosticSignals() {
  if (auto installed = umbra::InstallCrashReport(); !installed.has_value()) {
    UMBRA_LOG_WARNING(kCore, "{}; a crash will not be reported",
                      installed.error().message());
  }
  if (auto installed = umbra::InstallThreadStacks(); !installed.has_value()) {
    UMBRA_LOG_WARNING(kCore, "{}; SIGUSR1 and SIGQUIT will not show them",
                      installed.error().message());
  }
}

// The variable that makes OpenUSD name a stage's native instance
// prototypes (/__Prototype_1, ...) by the instances' paths. Without it,
// OpenUSD names them in the order that composition registers them, on many
// threads. Two processes that open one stage may then give one prototype
// different names. The render nodes of a cluster then disagree on the paths
// of the prims inside it.
constexpr const char* kDeterministicPrototypes =
    "USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY";

// Checks that the environment holds kDeterministicPrototypes=1, which a
// command that does work requires. Otherwise fails with kInvalidArgument,
// and says why and how to set it. umbra cannot set the variable itself.
// OpenUSD reads each of its settings once, as its libraries load before
// main, and keeps the value. A variable set in main reaches neither this
// process nor the child of a fork (Determinism in docs/architecture.md).
std::expected<void, Error> CheckDeterministicPrototypes() {
  const std::string_view held = Environment(kDeterministicPrototypes);
  if (held == "1") {
    return {};
  }
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read at startup, before threads.
  const std::string found = std::getenv(kDeterministicPrototypes) == nullptr
                                ? "unset"
                                : std::format("\"{}\"", held);
  return std::unexpected(Error(
      ErrorCode::kInvalidArgument,
      std::format("{0} is {1}, and umbra needs it to be 1: the render nodes "
                  "of a cluster must name a stage's native instance "
                  "prototypes alike, which OpenUSD does only with it; run "
                  "export {0}=1 before umbra",
                  kDeterministicPrototypes, found)));
}

// Runs `command` when it touches no hardware, and needs no check of the
// environment: a command's -h, `help`, `completion`, `version` and `stats`.
// Returns none for a command that does work.
std::optional<int> RunWithoutWork(const ParsedCommand& command) {
  if (command.Count("help") > 0) {
    const auto* const spec =
        std::ranges::find(kCommands, command.name(), &CommandSpec::name);
    std::print("{}", umbra::cli::FormatCommandHelp(kProgram, *spec));
    return umbra::commands::kExitSuccess;
  }
  if (command.name() == "help") {
    return umbra::commands::Help(command, kProgram, kCommands);
  }
  if (command.name() == "completion") {
    return umbra::commands::Completion(command, kProgram, kCommands);
  }
  if (command.name() == "version") {
    umbra::commands::PrintVersion(command);
    return umbra::commands::kExitSuccess;
  }
  if (command.name() == "stats") {
    return umbra::commands::Stats(command);
  }
  return std::nullopt;
}

// Runs the command, or shows its help when -h is given.
int Run(const ParsedCommand& global, const ParsedCommand& command) {
  if (const auto status = RunWithoutWork(command); status.has_value()) {
    return *status;
  }
  // A command that does work checks its environment before it touches
  // OpenUSD. Then it has oneTBB's pool threads set up, before any starts. A
  // render forks first, and has them set up in each process.
  if (auto checked = CheckDeterministicPrototypes(); !checked.has_value()) {
    return umbra::commands::UsageError(checked.error());
  }
  if (command.name() == "render") {
    return umbra::commands::Render(global, command);
  }
  umbra::base::thread::ConfigureThreadPoolWorkers();
  if (command.name() == "join") {
    return umbra::commands::Join(global, command);
  }
  if (command.name() == "check") {
    return umbra::commands::Check(command);
  }
  if (command.name() == "denoise") {
    return umbra::commands::Denoise(command);
  }
  if (command.name() == "encode") {
    return umbra::commands::Encode(command);
  }
  return umbra::commands::ListDevices(command);
}

}  // namespace

int main(int argc, char** const argv) {
  // Sets the main thread's floating point and crash stack before it computes
  // anything.
  umbra::base::thread::ConfigureThread();
  // Shows the log at its default settings, so that an error of the command
  // line shows.
  umbra::diagnostics::InstallLogging();

  // SAFETY: the C runtime passes argc arguments in argv.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<const char* const> args(argv, static_cast<std::size_t>(argc));
  UMBRA_UNSAFE_BUFFER_END
  const auto command_line =
      umbra::cli::Parse(kProgram, kCommands, args.subspan(1));
  if (!command_line.has_value()) {
    return umbra::commands::UsageError(command_line.error());
  }
  const ParsedCommand& global = command_line->global;
  if (auto configured = ConfigureLogging(global); !configured.has_value()) {
    // A bad UMBRA_LOG or flag is a usage error. A log file that cannot be
    // opened is a failure.
    return umbra::commands::Refused(configured.error());
  }
  InstallDiagnosticSignals();
  if (global.Count("help") > 0) {
    std::print("{}", umbra::commands::ProgramHelp(kProgram, kCommands));
    return umbra::commands::kExitSuccess;
  }
  if (global.Count("version") > 0) {
    umbra::commands::PrintVersion(global);
    return umbra::commands::kExitSuccess;
  }
  if (!command_line->command.has_value()) {
    // Shows the help, and fails, since there is nothing to do.
    if (global.Count("quiet") == 0) {
      std::print("{}", umbra::commands::ProgramHelp(kProgram, kCommands));
    }
    return umbra::commands::kExitFailure;
  }
  return Run(global, *command_line->command);
}
