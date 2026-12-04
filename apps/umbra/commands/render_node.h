// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra render-node --cluster=<name> [--devices=<list>]
// [--interface=<name>] [--cluster-token-file=<path>]` searches the network
// for the coordinator of its
// cluster (include/umbra/discovery/finder.h), joins it and renders its run
// on its devices (include/umbra/remote/render_node.h), then searches for
// the next, until SIGINT or SIGTERM stops it: in a run, it first leaves it
// cleanly, its films sent, and a second signal ends it at once.
// --interface limits the search and the connection to one network
// interface. With a cluster token (--cluster-token-file or
// UMBRA_CLUSTER_TOKEN), it joins only a coordinator that proves it holds
// the same, and proves it holds it (include/umbra/cluster/token.h);
// without one, it warns that any machine may pose as its coordinator. A
// coordinator found at one of the machine's own addresses is
// reached over the loopback, as `umbra render`'s own render node reaches
// it. It says on stderr when it finds a coordinator, joins it or ignores
// it, as one of another build or one that refused it, and when the run
// ends or the coordinator is gone; a render node whose coordinator is gone
// destroys its devices, with the stage, and searches again.
//
// `umbra render` runs the same render node in the child of its fork
// (apps/umbra/commands/render.h), given its coordinator's loopback
// endpoint instead of a cluster to search: it ignores the terminal's
// signals, which its coordinator alone acts on, shows no progress, which
// its coordinator shows on the same terminal, and ends once its run does,
// as its connection closes.
//
// 1. Check its options, initialize the libraries, resolve its devices
//    (apps/umbra/devices.h), show them unless -q, and open the mDNS
//    sockets.
// 2. Until a signal stops it, search for the coordinator of its cluster,
//    connect, create the devices, serve the run, and destroy them, which
//    frees the run's render data and the stage.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_RENDER_NODE_H_
#define UMBRA_APPS_UMBRA_COMMANDS_RENDER_NODE_H_

#include <array>
#include <optional>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/cluster/token.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra render-node`; --devices is checked by
// ResolveDevices.
inline constexpr std::array<cli::OptionSpec, 5> kRenderNodeOptions = {
    cli::ValueOption('\0', "cluster", "name", {},
                     "the cluster whose coordinator to render for "
                     "(required)"),
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices to render on (default: all)"),
    kInterfaceOption,
    kClusterTokenFileOption,
    kHelpOption,
};

// `umbra render-node`, as the parser and the help see it.
inline constexpr cli::CommandSpec kRenderNodeCommand = {
    .name = "render-node",
    .summary = "Render for the coordinator of a cluster",
    .options = kRenderNodeOptions,
    .arguments = {},
    .argument_choices = {},
};

// Runs `render_node`, the command `umbra render-node`, with `global`,
// umbra's global options, whose -q hides the devices it shows, until
// SIGINT or SIGTERM, or a failure. Gives umbra's exit status.
int RenderNode(const cli::ParsedCommand& global,
               const cli::ParsedCommand& render_node);

// Runs the render node of `umbra render` in the child of its fork, on the
// devices `devices` names, as --devices does, for the coordinator at
// `coordinator`, on the loopback, holding its parent's `token`, if any
// (include/umbra/cluster/token.h): ignores SIGINT, SIGTERM and SIGTSTP,
// hides the progress, starts oneTBB's named pool threads and initializes the
// libraries, connects, and serves the one run, until its connection
// closes. Its parent shows its devices. Gives the child's exit status.
int ServeForkedRenderNode(std::string_view devices,
                          const cluster::Endpoint& coordinator,
                          const std::optional<cluster::ClusterToken>& token);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_RENDER_NODE_H_
