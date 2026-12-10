// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The umbra executable:
//
//   umbra [--version] [-h | --help] [-q | --quiet] <command> [<args>]
//
// Each command has a file of its own in apps/umbra/commands/, with its
// options, its help and its run: `umbra devices` lists the devices it can
// render on (list_devices.h); `umbra render` renders a scene on them,
// as the coordinator of its own render node and of a cluster's
// (render.h); `umbra join` joins a cluster and renders for its coordinator
// (join.h); `umbra encode`
// encodes the frames of a run into movies (encode.h); `umbra version`, or
// `umbra --version`, shows the version (version.h); and `umbra help
// [<command>]`, or -h before or after a command, the help (help.h); and
// `umbra completion bash` the script that completes umbra in bash
// (completion.h). What they share, the exit statuses included, is in
// commands/command.h, their tables gathered in program.h, and the parser
// of the command line in command_line.h. Without a command, umbra shows
// its help and fails; -q silences it.
//
// Diagnostics go to stderr (docs/adr/0002-cli-diagnostics-on-stderr.md):
// errors, warnings and info are shown, -q shows errors only, and the
// UMBRA_LOG variable shows debug and trace messages, on stderr or in a file.
// The progress of each phase of a render goes there too, and -q hides it.
// The libraries report them through core; umbra presents them
// (log_output.h, progress_output.h).
// umbra exits with 0 on success, 1 on failure and 2 on a usage error; a
// render also with 75 when suspended and 130 when cancelled.
//
// 1. Configure the main thread as every umbra thread is: its
//    floating-point state (subnormals flushed to zero) and its crash stack
//    (include/umbra/core/thread_setup.h), before it computes; and show the
//    log at its default settings, so that an error of the command line is
//    shown.
// 2. Parse the command line against the global options and the commands'
//    tables (program.h); a malformed one is a usage error.
// 3. Configure diagnostics and progress from -q and UMBRA_LOG, so that
//    every later message, the libraries' included, is filtered.
// 4. Install the diagnostic signals: the crash report (crash_report.h), so
//    that a fatal signal in any command writes the signal and the stack on
//    stderr before it ends umbra as it would have; and the thread stacks
//    (thread_stacks.h), so that SIGUSR1 writes where every thread is and
//    umbra carries on, and SIGQUIT (Ctrl+\) writes the same and ends it.
// 5. Answer --help, --version, `help`, `version`, `completion` and a
//    command's -h without touching the hardware or the libraries.
// 6. For a command that does work, check that the environment holds
//    USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY=1, so that every process of a
//    cluster names a stage's native instance prototypes alike; without it
//    umbra stops with a usage error (Determinism in docs/architecture.md).
// 7. Have oneTBB's pool threads named as they start, which starts oneTBB, then
//    run the command, which initializes the libraries it needs once its
//    options are checked, and exit with its status. `umbra render` starts
//    oneTBB itself, in each of its two processes, since it forks its render
//    node before anything starts a thread (render.h).

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <format>
#include <print>
#include <span>
#include <string>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "commands/completion.h"
#include "commands/encode.h"
#include "commands/help.h"
#include "commands/join.h"
#include "commands/list_devices.h"
#include "commands/render.h"
#include "commands/version.h"
#include "crash_report.h"
#include "log_output.h"
#include "program.h"
#include "progress_output.h"
#include "thread_stacks.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"

namespace {

using ::umbra::cli::CommandSpec;
using ::umbra::cli::ParsedCommand;
using ::umbra::commands::kCommands;
using ::umbra::commands::kProgram;
using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::core::LogLevel;
using ::umbra::diagnostics::LogSettings;

// The value of an environment variable, or empty when it is unset.
std::string_view Environment(const char* const name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read at startup, before threads.
  const char* const value = std::getenv(name);
  return value == nullptr ? std::string_view() : std::string_view(value);
}

// The settings of -q and UMBRA_LOG: info and warnings, unless -q hides
// them, and the debug and trace messages UMBRA_LOG enables.
std::expected<LogSettings, Error> LoggingSettings(const ParsedCommand& global) {
  const LogSettings base(global.Count("quiet") > 0 ? LogLevel::kError
                                                   : LogLevel::kInfo);
  return umbra::diagnostics::ParseLogSettings(Environment("UMBRA_LOG"), base);
}

// Whether `settings` ask for trace messages from any component.
bool HasTraceThreshold(const LogSettings& settings) {
  for (std::size_t index = 0; index < umbra::core::kLogComponentCount;
       ++index) {
    if (settings.filter().threshold(static_cast<umbra::core::LogComponent>(
            index)) == LogLevel::kTrace) {
      return true;
    }
  }
  return false;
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
                                : umbra::diagnostics::ProgressDisplay::kShown);
  if (HasTraceThreshold(*settings) && !umbra::core::IsTraceCompiled()) {
    UMBRA_LOG_WARNING(kCore,
                      "trace messages exist in debug builds only; this is a "
                      "release build");
  }
  return {};
}

// Installs the crash report and the thread stacks before any command
// runs, so that they cover all of them; warns when it cannot.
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

// The variable that has OpenUSD name a stage's native instance prototypes
// (/__Prototype_1, ...) by the instances' paths rather than in the order
// composition, on many threads, happens to register them: without it, two
// processes opening one stage may give the same prototype different names,
// and the render nodes of a cluster disagree on the paths of the prims
// inside it.
constexpr const char* kDeterministicPrototypes =
    "USD_ASSIGN_PROTOTYPES_DETERMINISTICALLY";

// Checks that the environment holds kDeterministicPrototypes=1, which a
// command that does work requires; fails with kInvalidArgument, saying why
// and how to set it, otherwise. umbra cannot set it itself: OpenUSD reads
// each of its settings once, as its libraries load, before main, and keeps
// the value, so a variable set in main would reach neither this process
// nor the child of a fork (Determinism in docs/architecture.md).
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

// Runs the command, or shows its help when -h is given.
int Run(const ParsedCommand& global, const ParsedCommand& command) {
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
  // The commands that do work: the environment they need first, before any
  // touches OpenUSD, then the names of oneTBB's pool threads, before any
  // starts; a render forks first, and names them in each process.
  if (auto checked = CheckDeterministicPrototypes(); !checked.has_value()) {
    return umbra::commands::UsageError(checked.error());
  }
  if (command.name() == "render") {
    return umbra::commands::Render(global, command);
  }
  umbra::core::NameThreadPoolWorkers();
  if (command.name() == "join") {
    return umbra::commands::Join(global, command);
  }
  if (command.name() == "encode") {
    return umbra::commands::Encode(command);
  }
  return umbra::commands::ListDevices();
}

}  // namespace

int main(int argc, char** const argv) {
  // The main thread's floating point and crash stack, before it computes
  // anything.
  umbra::core::ConfigureThread();
  // The log at its default settings, so that an error of the command line
  // shows.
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
    // A bad UMBRA_LOG or flag is a usage error; a log file that cannot be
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
    // The help, and a failure, since there was nothing to do.
    if (global.Count("quiet") == 0) {
      std::print("{}", umbra::commands::ProgramHelp(kProgram, kCommands));
    }
    return umbra::commands::kExitFailure;
  }
  return Run(global, *command_line->command);
}
