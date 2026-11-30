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
// alone or as the coordinator of a cluster (render.h); `umbra worker`
// renders for the coordinator of a cluster (worker.h); `umbra encode`
// encodes the frames of a run into movies (encode.h); `umbra version`, or
// `umbra --version`, shows the version (version.h); and `umbra help
// [<command>]`, or -h before or after a command, the help (help.h). What
// they share, the exit statuses included, is in commands/command.h, and
// the parser of the command line in command_line.h. Without a command,
// umbra shows its help and fails; -q silences it.
//
// Diagnostics go to stderr (docs/adr/0002-cli-diagnostics-on-stderr.md):
// errors, warnings and info are shown, -q shows errors only, and the
// UMBRA_LOG variable shows debug and trace messages, on stderr or in a file.
// The progress of each phase of a render goes there too, and -q hides it.
// umbra exits with 0 on success, 1 on failure and 2 on a usage error; a
// render also with 75 when suspended and 130 when cancelled.
//
// 1. Set the main thread's floating-point state (subnormals flushed to
//    zero; see include/umbra/core/floating_point.h) before it computes.
// 2. Parse the command line against the global options below and the
//    commands' tables; a malformed one is a usage error.
// 3. Configure diagnostics and progress from -q and UMBRA_LOG, so that
//    every later message, the libraries' included, is filtered.
// 4. Answer --help, --version, `help`, `version` and a command's -h
//    without touching the hardware or the libraries.
// 5. Run the command, which initializes the libraries it needs once its
//    options are checked, and exit with its status.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <print>
#include <span>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "commands/encode.h"
#include "commands/help.h"
#include "commands/list_devices.h"
#include "commands/render.h"
#include "commands/version.h"
#include "commands/worker.h"
#include "umbra/core/error.h"
#include "umbra/core/floating_point.h"
#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"

namespace {

using ::umbra::cli::CommandSpec;
using ::umbra::cli::OptionSpec;
using ::umbra::cli::ParsedCommand;
using ::umbra::core::Error;
using ::umbra::core::LogFilter;
using ::umbra::core::LogLevel;

// The options given before a command.
constexpr std::array<OptionSpec, 3> kGlobalOptions = {
    umbra::cli::FlagOption('\0', "version", "show the version"),
    umbra::commands::kHelpOption,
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

// umbra's commands, in the order its help lists them.
constexpr std::array<CommandSpec, 6> kCommands = {
    umbra::commands::kDevicesCommand, umbra::commands::kRenderCommand,
    umbra::commands::kEncodeCommand,  umbra::commands::kWorkerCommand,
    umbra::commands::kVersionCommand, umbra::commands::kHelpCommand,
};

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
  if (command.name() == "version") {
    umbra::commands::PrintVersion(command);
    return umbra::commands::kExitSuccess;
  }
  if (command.name() == "worker") {
    return umbra::commands::Worker(command);
  }
  if (command.name() == "encode") {
    return umbra::commands::Encode(command);
  }
  if (command.name() == "render") {
    return umbra::commands::Render(global, command);
  }
  return umbra::commands::ListDevices();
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
    return umbra::commands::UsageError(command_line.error());
  }
  const ParsedCommand& global = command_line->global;
  if (auto configured = ConfigureLogging(global); !configured.has_value()) {
    // A bad UMBRA_LOG or flag is a usage error; a log file that cannot be
    // opened is a failure.
    return umbra::commands::Refused(configured.error());
  }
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
