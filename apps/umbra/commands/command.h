// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra's commands in apps/umbra/commands/ share:
//
// - the exit statuses, and how an error becomes one;
// - the options that more than one command takes;
// - the scene that a command works on, and its render plan;
// - the cluster of --cluster, and its cluster token;
// - the libraries that a command initializes before it touches the hardware or
//   a scene.
//
// Exit statuses. A script, or the scheduler of a render farm, does not read
// umbra's messages. It reads the exit status, the number that a program leaves
// as it ends. It has to know what to do next, so the status tells the cases
// apart:
//
//   status   meaning                                    message
//   0        success
//   1        a failure that umbra gives up on           "fatal: ..."
//   2        a usage error: a command line or an        "error: ..."
//            environment that umbra cannot accept
//   3        a render reached the pass of --to-pass,
//            and left frames with passes to render
//   75       a render was suspended, and the same
//            command resumes it; or SIGINT or
//            SIGTERM stopped an encode or a denoise
//   130      a render was cancelled
//
// The messages go to stderr (docs/adr/0002-cli-diagnostics-on-stderr.md).

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "command_line.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/discovery/cluster.h"
#include "umbra/network/transport/token.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The exit statuses (docs/adr/0002-cli-diagnostics-on-stderr.md): success,
// a failure that umbra gives up on, and a command line or environment that
// umbra cannot accept.
inline constexpr int kExitSuccess = 0;
inline constexpr int kExitFailure = 1;
inline constexpr int kExitUsage = 2;
// The exit status of a render that did all that --to-pass asks, and left at
// least one frame unfinished. The same command without the option renders the
// rest.
inline constexpr int kExitUnfinished = 3;
// The exit statuses of a render that stops early. A suspended render
// leaves a checkpoint to resume from, and exits with EX_TEMPFAIL of
// sysexits.h. A render
// cancelled by SIGINT exits with 128 + SIGINT. A shell reports a process that
// SIGINT ends with the same status.
inline constexpr int kExitSuspended = 75;
// The exit status of an encode or a denoise that a stop signal stops. It is a
// suspended render's: a render farm runs the command again, with --overwrite
// for an encode.
inline constexpr int kExitStopped = kExitSuspended;
inline constexpr int kExitCancelled = 130;

// -h, --help, which umbra and every command take.
inline constexpr cli::OptionSpec kHelpOption =
    cli::FlagOption('h', "help", "show this help");

// The options of a command that has no options of its own.
inline constexpr std::array<cli::OptionSpec, 1> kHelpOnly = {kHelpOption};

// --interface, which `render` and `join` take.
inline constexpr cli::OptionSpec kInterfaceOption =
    cli::ValueOption('\0', "interface", "name", {},
                     "the network interface of the cluster (default: all)");

// --cluster-token-file, which `render` and `join` take.
inline constexpr cli::OptionSpec kClusterTokenFileOption = cli::ValueOption(
    '\0', "cluster-token-file", "path", {},
    "the file of the cluster token, readable by its owner alone "
    "(default: UMBRA_CLUSTER_TOKEN)");

// The environment variable that holds the cluster token.
// --cluster-token-file gives the cluster token instead.
inline constexpr const char* kClusterTokenVariable = "UMBRA_CLUSTER_TOKEN";

// Reports a usage error as "error:", and returns kExitUsage.
int UsageError(const base::core::Error& error);

// Reports a failure that umbra gives up on as "fatal:", and returns
// kExitFailure.
int Failure(const base::core::Error& error);

// Reports `error` and returns its exit status. An error of
// kInvalidArgument is a usage error. Any other error is a failure.
int Refused(const base::core::Error& error);

// Initializes the libraries that umbra uses, in order. A command calls it
// after it configures the diagnostics. So the libraries' messages reach
// umbra's log (docs/adr/0002-cli-diagnostics-on-stderr.md).
[[nodiscard]] std::expected<void, base::core::Error> InitializeLibraries();

// The scene that `command` works on, which is its one argument. The
// command is `render`, `denoise`, `encode` or `stats`. Fails with
// kInvalidArgument when the command has no argument, or more than one.
[[nodiscard]] std::expected<std::string_view, base::core::Error> SceneOf(
    const cli::ParsedCommand& command);

// The command line of `umbra <command>` on `scene`, as a command names the
// next one to run: "umbra stats shots/shot010.usda". --render-settings
// follows when `settings` is not empty, and --root when `root` is not
// coordinator::directory::kDefaultRoot.
[[nodiscard]] std::string SceneCommand(std::string_view command,
                                       std::string_view scene,
                                       std::string_view settings,
                                       std::string_view root);

// The render plan of `scene`, with the RenderSettings prim named
// `settings`. Empty `settings` selects the stage's renderSettingsPrimPath
// (render::frontend::session::FindRenderSettings). The plan is read
// without the scene's payloads. On failure, ReadScenePlan reports the
// error and returns the exit status:
// - a usage error when the name or the stage chooses no single
//   RenderSettings prim;
// - a failure when the scene cannot be read.
[[nodiscard]] std::expected<render::frontend::session::RenderPlan, int>
ReadScenePlan(std::string_view scene, std::string_view settings);

// The cluster that a coordinator node orchestrates, or that a render node
// renders for, and where on the network it is.
struct ClusterOptions {
  // The cluster's name, from --cluster. It is none for a render on the
  // machine's own devices alone.
  std::optional<network::discovery::ClusterName> cluster;
  // The network interface, from --interface. It is none for every
  // interface with multicast. It views argv.
  std::optional<std::string_view> interface;
  // The TCP port that the coordinator node listens on, from --port, in
  // [1, 65535]. It is none when the system chooses the port.
  std::optional<base::identity::Port> port;
  // The cluster token (include/umbra/network/transport/token.h), from
  // --cluster-token-file or UMBRA_CLUSTER_TOKEN. It is none for a cluster
  // open to any machine. The child that `umbra render` forks holds its
  // parent's cluster token.
  std::optional<network::transport::ClusterToken> token;
};

// Reads the --cluster, --interface, --port and --cluster-token-file of
// `command`, and the cluster token of UMBRA_CLUSTER_TOKEN. Fails with
// kInvalidArgument when:
// - the name is not a valid cluster name;
// - --interface, --port or --cluster-token-file comes without --cluster;
// - the port is out of range;
// - both the variable and the file give a cluster token;
// - the file cannot be read, or others than its owner may access it;
// - the text is not a valid cluster token.
[[nodiscard]] std::expected<ClusterOptions, base::core::Error>
ParseClusterOptions(const cli::ParsedCommand& command);

// Which end of a cluster a command is.
enum class ClusterEnd : std::uint8_t {
  // `umbra render --cluster`.
  kCoordinatorNode,
  // `umbra join`.
  kRenderNode,
};

// Warns that the cluster of `options` has no cluster token. For a
// coordinator node, any machine that reaches it can then join it. For a render
// node, any machine can pose as its coordinator node. Warns nothing without
// --cluster, or with a cluster token. A command calls it once, at startup.
void WarnOpenCluster(const ClusterOptions& options, ClusterEnd end);

// The members that open the line of every dry run, `umbra render`'s, `umbra
// encode`'s and `umbra denoise`'s: umbra's version and the commit it is built
// from, in full; the name of `scene`, the stem of its file; `settings`, the
// settings' name; and `directory`, the settings' directory, as an absolute,
// normal path, or as it is when it has none. penumbra reads the line from its
// own release alone, so the line carries no schema
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
[[nodiscard]] base::bridge::json::Object DryRunHead(
    std::string_view scene, std::string settings,
    const std::filesystem::path& directory);

// `path` as an absolute, normal path, or as a normal path when the working
// directory cannot be read.
[[nodiscard]] std::string AbsoluteText(const std::filesystem::path& path);

// Prints `line`, the line of a dry run, on stdout as one line of JSON.
// Returns kExitSuccess, or kExitFailure with the error reported when the line
// fails to serialize.
int PrintDryRunLine(const base::bridge::json::Value& line);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
