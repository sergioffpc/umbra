// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra join` makes the machine a render node of a cluster:
//
//   umbra join --cluster=<name> [--devices=<list>]
//              [--interface=<name>] [--cluster-token-file=<path>]
//
// The problem. A render on one machine may take hours. Other machines could
// share the work, but someone would have to tell each of them which render to
// help, and at what address.
//
// The solution. The user starts `umbra join` once on each machine, with the
// name of the cluster. The render node searches the network for the coordinator
// node of that name (include/umbra/network/discovery/finder.h). It joins the
// coordinator node, and renders its run on the machine's devices
// (include/umbra/network/service/render_node.h). Then it searches for the next
// one:
//
// 1. Check the options and initialize the libraries. Resolve the devices
//    (apps/umbra/devices.h), show them unless -q, and open the mDNS sockets,
//    which carry the search.
// 2. Until a signal stops the render node, repeat:
//    a. search for the cluster's coordinator node, and connect to it;
//    b. create the devices and serve the run;
//    c. destroy the devices, which frees the run's render data and the stage.
//       This also happens when the coordinator node is gone.
//
// One kind of device. A render node has CPU devices or GPU devices, and a run
// is for one of the two (include/umbra/contract/metric/device_kind.h). When
// they differ, the render node takes no part: it says so, opens no scene, and
// waits for the next run. A machine offers both kinds with two `umbra join` at
// once, one with --devices=all,cpu and one with --devices=all,gpu.
//
// Signals. SIGINT or SIGTERM stops the render node. During a run, it first
// leaves the run cleanly, with its partial films sent, so that what it rendered
// is not lost. A second signal ends it at once.
//
// The network. --interface limits the search and the connection to one network
// interface. A coordinator node on the same machine is reached over the
// loopback, the address by which a machine reaches itself. A cluster token
// comes from --cluster-token-file or UMBRA_CLUSTER_TOKEN
// (include/umbra/network/transport/token.h). With one, the render node joins
// only a coordinator node that proves it holds the same token, and proves that
// it holds the token too. Without one, it warns that any machine may pose as
// its coordinator node.
//
// What it reports on stderr:
//
// - it finds a coordinator node, joins it, or ignores it, because that one is
//   of another build or refused it;
// - the run ends, or the coordinator node is gone.
//
// The child of `umbra render`. That command runs the same render node in the
// child of its fork (apps/umbra/commands/render.h). The child gets the address
// of its coordinator node, so it searches for none. It differs in four more
// ways:
//
// - it ignores SIGINT, SIGTERM and SIGTSTP, which its coordinator node alone
//   acts on;
// - it shows no progress, since its coordinator node shows the run's;
// - it writes through its coordinator node, when that one draws its progress on
//   a terminal;
// - it ends when its run ends, as its connection closes.
//
// Writing through the coordinator node keeps one writer on the terminal
// (apps/umbra/stderr_output.h). The stderr of the child is then the write end
// of a pipe, and its coordinator node writes what comes out of the other end
// (apps/umbra/stderr_relay.h). This has four effects:
//
// - Everything the child writes on stderr takes the pipe: its log lines, a
//   library's own messages, a broken assertion, the crash report and SIGUSR1's
//   thread stacks.
// - The child finds no terminal, so its lines carry no cursor movement.
// - SIGQUIT's thread stacks go to the terminal itself, which the child keeps
//   open for them (apps/umbra/thread_stacks.h). Ctrl-\ ends the coordinator
//   node too, which then relays nothing.
// - The child ignores SIGPIPE, the signal of a write to a pipe that no one
//   reads. Once its coordinator node is gone, a write on stderr fails, and the
//   text is dropped. The child still ends on its lost connection, as it does
//   with any stderr.
//
// Off a terminal, and with -q, the child keeps the stderr it inherits.

#pragma once

#include <array>
#include <optional>

#include "command_line.h"
#include "commands/command.h"
#include "devices.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/transport/token.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra join`. ParseDevices in
// include/umbra/device/pipeline/device_choice.h reads
// --devices.
inline constexpr std::array<cli::OptionSpec, 5> kJoinOptions = {
    cli::ValueOption('\0', "cluster", "name", {},
                     "the cluster to join (required)"),
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices to render on, of one kind: all,cpu, all,gpu "
                     "or names (default: all,cpu)"),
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
// - `devices`, the devices to render on, at least one;
// - `coordinator_node`, the coordinator node's endpoint on the loopback;
// - `token`, the parent's cluster token, if any
//   (include/umbra/network/transport/token.h);
// - `relayed_stderr`, the write end of the pipe that the parent relays, if
//   any. The child takes it as its stderr, and closes the descriptor given.
//   Without it, the child keeps the stderr it inherits.
//
// The child first writes through its parent, when given the pipe. It
// ignores SIGINT, SIGTERM and SIGTSTP, and hides the progress. It has
// oneTBB's pool threads set up, and initializes the libraries. Then it
// connects, and serves the one run until its connection closes. The parent
// shows the child's devices. Returns the child's exit status, which is
// success only when the run ends.
int ServeForkedRenderNode(
    const devices::DeviceChoice& devices,
    const network::transport::Endpoint& coordinator_node,
    const std::optional<network::transport::ClusterToken>& token,
    std::optional<int> relayed_stderr);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
