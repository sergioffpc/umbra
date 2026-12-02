// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra worker --cluster=<name> [--devices=<list>] [--interface=<name>]`
// searches the network for the coordinator of its cluster
// (include/umbra/discovery/finder.h), joins it and renders its run on its
// devices (include/umbra/remote/worker.h), then searches for the next,
// until SIGINT or SIGTERM stops it: in a run, it first leaves it cleanly,
// returning the passes it did not render, and a second signal ends it at
// once. --interface limits the search and the connection to one network
// interface. It says on stderr when it finds a coordinator, joins it or
// ignores it, as one of another build, and when the run ends or the
// coordinator is gone.
//
// 1. Check its options, initialize the libraries, resolve its devices
//    (apps/umbra/devices.h) and open the mDNS sockets.
// 2. Until a signal stops it, search for the coordinator of its cluster,
//    connect, create the devices, serve the run, and destroy them, which
//    frees the run's render data.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_WORKER_H_
#define UMBRA_APPS_UMBRA_COMMANDS_WORKER_H_

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra worker`; --devices is checked by ResolveDevices.
inline constexpr std::array<cli::OptionSpec, 4> kWorkerOptions = {
    cli::ValueOption('\0', "cluster", "name", {},
                     "the cluster whose coordinator to render for "
                     "(required)"),
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices to render on (default: all)"),
    kInterfaceOption,
    kHelpOption,
};

// `umbra worker`, as the parser and the help see it.
inline constexpr cli::CommandSpec kWorkerCommand = {
    .name = "worker",
    .summary = "Render for the coordinator of a cluster",
    .options = kWorkerOptions,
    .arguments = {},
    .argument_choices = {},
};

// Runs `worker`, the command `umbra worker`, until SIGINT or SIGTERM, or a
// failure. Gives umbra's exit status.
int Worker(const cli::ParsedCommand& worker);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_WORKER_H_
