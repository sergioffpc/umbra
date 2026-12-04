// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra's commands share (apps/umbra/commands/): the exit statuses
// and how an error becomes one, the options more than one command takes,
// the scene a command works on, the cluster of --cluster, and the
// libraries a command initializes before it touches the hardware or a
// scene.
//
// Errors go to stderr (docs/adr/0002-cli-diagnostics-on-stderr.md): a
// command line or environment umbra cannot accept is a usage error, shown
// as "error:" and exiting with 2; a failure umbra gives up on is shown as
// "fatal:" and exits with 1. A render also exits with 75 when suspended
// and 130 when cancelled.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_COMMAND_H_
#define UMBRA_APPS_UMBRA_COMMANDS_COMMAND_H_

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "command_line.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The exit statuses (docs/adr/0002-cli-diagnostics-on-stderr.md): success,
// a failure umbra gave up on, and a command line or environment it could
// not accept.
inline constexpr int kExitSuccess = 0;
inline constexpr int kExitFailure = 1;
inline constexpr int kExitUsage = 2;
// A render's: suspended, with a checkpoint to try again from later
// (EX_TEMPFAIL of sysexits.h), and cancelled by SIGINT (128 + SIGINT, as a
// shell reports a process SIGINT ended).
inline constexpr int kExitSuspended = 75;
inline constexpr int kExitCancelled = 130;

// -h, --help: taken by umbra and by every command.
inline constexpr cli::OptionSpec kHelpOption =
    cli::FlagOption('h', "help", "show this help");

// The options of a command that has no options of its own.
inline constexpr std::array<cli::OptionSpec, 1> kHelpOnly = {kHelpOption};

// --interface, taken by `render` and `render-node`.
inline constexpr cli::OptionSpec kInterfaceOption =
    cli::ValueOption('\0', "interface", "name", {},
                     "the network interface of the cluster (default: all)");

// Reports a usage error and returns its exit code.
int UsageError(const core::Error& error);

// Reports the failure umbra gives up on, as "fatal:", and returns its
// exit code.
int Failure(const core::Error& error);

// Reports `error` as a usage error when it is kInvalidArgument and as a
// failure otherwise, and gives its exit code.
int Refused(const core::Error& error);

// Initializes the libraries umbra uses, in order, once diagnostics are
// configured, so that their messages reach umbra's log
// (docs/adr/0002-cli-diagnostics-on-stderr.md).
[[nodiscard]] std::expected<void, core::Error> InitializeLibraries();

// The commit umbra was built from, abbreviated to 12 hex digits, with
// "-dirty" kept; empty when unknown.
[[nodiscard]] std::string ShortCommit(std::string_view commit);

// The scene `command`, `render` or `encode`, works on: its one argument.
[[nodiscard]] std::expected<std::string_view, core::Error> SceneOf(
    const cli::ParsedCommand& command);

// The cluster a render coordinates, or a render node renders for, and
// where.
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
[[nodiscard]] std::expected<ClusterOptions, core::Error> ParseClusterOptions(
    const cli::ParsedCommand& command);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_COMMAND_H_
