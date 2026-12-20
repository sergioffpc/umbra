// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra join --cluster=<name> [--devices=<list>] [--interface=<name>]
// [--cluster-token-file=<path>]` makes the machine a render node of a
// cluster. The render node searches the network for its cluster's
// coordinator node (include/umbra/network/discovery/finder.h). It joins the
// coordinator node and renders its run on the machine's devices
// (include/umbra/network/service/render_node.h). Then it searches for the next
// coordinator node.
//
// SIGINT or SIGTERM stops the render node. During a run, the render node
// first leaves the run cleanly, with its partial films sent. A second
// signal ends it at once.
//
// --interface limits the search and the connection to one network
// interface. A cluster token comes from --cluster-token-file or
// UMBRA_CLUSTER_TOKEN (include/umbra/network/transport/token.h). With one, the
// render node joins only a coordinator node that proves it holds the same
// cluster token. The render node proves it holds the cluster token too.
// Without one, the render node warns that any machine may pose as its
// coordinator node.
//
// The render node reaches a coordinator node at one of the machine's own
// addresses over the loopback. The render node of `umbra render` reaches
// its coordinator node the same way. The render node reports on stderr when:
// - it finds a coordinator node, joins it, or ignores it, because the
//   coordinator node is of another build or refused it;
// - the run ends, or the coordinator node is gone.
//
// When its coordinator node is gone, the render node destroys its devices,
// with the stage, and searches again.
//
// `umbra render` runs the same render node in the child of its fork
// (apps/umbra/commands/render.h). The child gets its coordinator node's
// loopback endpoint instead of a cluster to search. The child differs in
// four ways:
// - it ignores the terminal's signals, which its coordinator node alone acts
//   on;
// - it shows no progress, since its coordinator node shows the run's;
// - it writes through its coordinator node, when that one draws its
//   progress on a terminal;
// - it ends when its run ends, as its connection closes.
//
// Writing through the coordinator node keeps one writer on the terminal
// (apps/umbra/stderr_output.h). The child's stderr is then the write end of
// a pipe that its coordinator node relays (apps/umbra/stderr_relay.h):
// - Everything the child writes on stderr takes the pipe: its log lines, a
//   library's own messages, a broken assertion, the crash report and
//   SIGUSR1's thread stacks.
// - The child finds no terminal, so its lines carry no cursor movement.
// - SIGQUIT's thread stacks go to the terminal itself, which the child
//   keeps open for them (apps/umbra/thread_stacks.h). Ctrl-\ ends the
//   coordinator node too, which then relays nothing.
// - The child ignores SIGPIPE. Once its coordinator node is gone, a write
//   on stderr fails, and the text is dropped. The child still ends on its
//   lost connection, as it does with any stderr.
//
// Off a terminal, and with -q, the child keeps the stderr it inherits.
//
// 1. Check the options and initialize the libraries. Resolve the devices
//    (apps/umbra/devices.h), show them unless -q, and open the mDNS
//    sockets.
// 2. Until a signal stops the render node, repeat:
//    a. search for the cluster's coordinator node, and connect to it;
//    b. create the devices and serve the run;
//    c. destroy the devices, which frees the run's render data and the
//       stage.

#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra join`. ResolveDevices checks --devices.
inline constexpr std::array<cli::OptionSpec, 5> kJoinOptions = {
    cli::ValueOption('\0', "cluster", "name", {},
                     "the cluster to join (required)"),
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices to render on, or all (default: all)"),
    kInterfaceOption,
    kClusterTokenFileOption,
    kHelpOption,
};

// `umbra join`, as the parser and the help see it.
inline constexpr cli::CommandSpec kJoinCommand = {
    .name = "join",
    .summary = "Join a cluster and render for its coordinator node",
    .options = kJoinOptions,
    .arguments = {},
    .argument_choices = {},
};

// Runs `command`, the command line of `umbra join`, until SIGINT,
// SIGTERM or a failure. `global` holds umbra's global options. Its -q
// hides the devices that the command shows. Returns umbra's exit status.
int Join(const cli::ParsedCommand& global, const cli::ParsedCommand& command);

// Runs the render node of `umbra render` in the child of its fork. The
// arguments are:
// - `devices`, the devices to render on, written as --devices writes them;
// - `coordinator_node`, the coordinator node's endpoint on the loopback;
// - `token`, the parent's cluster token, if any
//   (include/umbra/network/transport/token.h);
// - `relayed_stderr`, the write end of the pipe that the parent relays, if
//   any. The child takes it as its stderr, and closes the descriptor given.
//   Without it, the child keeps the stderr it inherits.
//
// The child first writes through its parent, when given the pipe. It
// ignores SIGINT, SIGTERM and SIGTSTP, and hides the progress. It names
// oneTBB's pool threads, and initializes the libraries. Then it connects,
// and serves the one run until its connection closes. The parent shows the
// child's devices. Returns the child's exit status, which is success only
// when the run ends.
int ServeForkedRenderNode(
    std::string_view devices,
    const network::transport::Endpoint& coordinator_node,
    const std::optional<network::transport::ClusterToken>& token,
    std::optional<int> relayed_stderr);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
