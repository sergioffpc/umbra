// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra render [--devices=cpu0,gpu0 | --devices=none] [--settings=<prim>]
// [--frames=<start>..<end>] [--step=<step>] [--display=tev[://host[:port]]]
// [--root=<dir>] [--overwrite | --resume] [--stats] [--no-checkpoint]
// [--checkpoint-interval=<duration>] [--film-interval=<loopback>,<network>]
// [--cluster=<name> [--interface=<name>] [--port=<port>]
// [--cluster-token-file=<path>]] <scene>` renders
// each frame of the scene (apps/umbra/frames.h) into its run directory
// (include/umbra/resume/run_directory.h), as the coordinator of a
// distributed render (include/umbra/coordinator/coordinator.h), on one
// machine and on a cluster alike: it reads the render settings without
// Hydra, hands out the sample passes of each product frame to its render
// nodes, folds the partial films they send back, denoises the products
// that ask for it through Open Image Denoise, on the CPU, and writes them
// as OpenEXR files (include/umbra/render/product_file.h); with --stats, it
// writes each frame's figures to a JSON file of its own
// (apps/umbra/stats_report.h) in the run directory. With --display, it
// also shows the frames in tev as they render (apps/umbra/tev.h).
//
// The render nodes render. `umbra render` forks one of its own, on the
// devices --devices names (apps/umbra/devices.h), all by default, which
// opens the stage itself, syncs and commits each frame through Hydra on its
// devices and renders the passes it is handed
// (apps/umbra/commands/render_node.h); the two are two processes, which
// share no memory and talk over TCP on the loopback, as a render node on
// another machine talks over the network
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).
// --devices=none forks none: the coordinator then renders only with the
// render nodes that join it, which needs --cluster.
//
// With --cluster=<name>, it is the coordinator of that cluster: it claims
// and announces the cluster's name by mDNS while it renders, refusing to
// start when another machine has it, and withdraws it when the run ends
// (include/umbra/discovery/announcer.h); the render nodes of the cluster
// (`umbra render-node`) find it and join at any time, each accepted only
// once the stage it opened is the coordinator's. --interface=<name> limits
// the announcement and the listening socket to one network interface;
// --port=<port> names the port the coordinator listens on, which the system
// chooses otherwise. The coordinator always listens on the loopback too.
// With a cluster token, of --cluster-token-file or UMBRA_CLUSTER_TOKEN, it
// accepts only the render nodes that prove they hold the same, and proves
// it holds it to each (include/umbra/cluster/token.h); its own render node
// holds it too. With --cluster and no token, it warns that any machine
// that reaches it can join.
// --film-interval sets T, how often a render node sends a partial film: 1 s
// over the loopback and 30 s over a network by default (apps/umbra/
// intervals.h).
//
// While it renders, the coordinator writes a checkpoint of the frame in
// progress in the run directory every 10 minutes, or every
// --checkpoint-interval, unless --no-checkpoint, and deletes it once every
// frame is written. SIGTERM and SIGTSTP suspend the render: the coordinator
// hands out no more passes and asks every render node to leave, their films
// sent, then writes the checkpoint, and umbra exits with 75. SIGINT cancels
// it: nothing of the frame in progress is written, the checkpoint is
// deleted, and umbra exits with 130. A second signal ends umbra at once,
// with 1, leaving the last periodic checkpoint
// (include/umbra/render/checkpoint.h). The render node of the fork ignores
// these signals: the coordinator alone acts on them. --resume continues
// the run whose checkpoint is in the run directory, once it is known to be
// the same run (include/umbra/resume/resume.h): it skips the frames written
// before the checkpoint, has the render nodes render only the samples the
// checkpoint's frame does not hold, and appends to the report.
//
// 1. Check its options before anything slow, so a usage error costs
//    nothing: --devices=none without --cluster, and a --film-interval that
//    is not <loopback>,<network>, among them.
// 2. Open the sockets it listens on: on the loopback alone, or, with
//    --cluster, on --interface's address or every address, and the loopback,
//    with the mDNS sockets of its announcement.
// 3. Fork, unless --devices=none, before anything starts a thread: the
//    child closes the sockets, ignores the terminal's signals and runs the
//    render node, which connects over the loopback and ends once its
//    connection closes.
// 4. Start oneTBB and initialize the libraries. Read the render's plan from
//    the scene's layers, without their payloads: its frames, refused when
//    there are several and a product's name has no frame token, and its run
//    directory, refused when it holds files without --overwrite or
//    --resume, or holds no checkpoint with --resume. With --cluster, claim
//    the cluster's name, so that a name taken stops the render before
//    anything slow.
// 5. Only then, empty the run directory for --overwrite, or create it,
//    unless --resume, and open the report of --stats in it, appended to
//    with --resume, so that a run that cannot start leaves the previous
//    one's files as they were. From then on, SIGINT, SIGTERM and SIGTSTP
//    ask the run to stop.
// 6. Coordinate the run, frame after frame, each frame's line of the report
//    written as its report is made; the coordinator logs each frame's
//    summary line, and the cluster map at the end
//    (docs/adr/0023-phases-are-timed-and-reported.md). A run that completes
//    deletes its checkpoint; one that suspends writes it; one cancelled
//    deletes it. The cluster's announcement is withdrawn, and the render
//    node of the fork reaped, as the render returns, whether it succeeded
//    or not.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_RENDER_H_
#define UMBRA_APPS_UMBRA_COMMANDS_RENDER_H_

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// --cluster of `render`; `render-node` has its own, which names the
// cluster to render for.
inline constexpr cli::OptionSpec kClusterOption =
    cli::ValueOption('\0', "cluster", "name", {},
                     "the cluster to be the coordinator of, announced by mDNS");

// --port, taken by `render` alone: render nodes find the port by mDNS.
inline constexpr cli::OptionSpec kPortOption = cli::ValueOption(
    '\0', "port", "port", {},
    "the TCP port to listen on for the render nodes of --cluster, from 1 "
    "to 65535 (default: one the system chooses)");

// The options of `umbra render`; their values are checked by the functions
// that read them (ResolveDevices, ParseFrames, ParseStep, ParseDisplay,
// PrepareRunDirectory, ParseRunOptions, ParseFilmIntervals,
// ParseClusterOptions).
inline constexpr std::array<cli::OptionSpec, 17> kRenderOptions = {
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices of its own render node, or none for the "
                     "render nodes of --cluster alone (default: all)"),
    cli::ValueOption('\0', "settings", "prim", {},
                     "the RenderSettings prim to render with "
                     "(default: the stage's)"),
    cli::ValueOption('\0', "frames", "start..end", {},
                     "the time codes to render, both included, or one "
                     "(default: the stage's start to end)"),
    cli::ValueOption('\0', "step", "step", {},
                     "the time codes between two frames (default: 1)"),
    cli::ValueOption('\0', "display", "tev[://host[:port]]", {},
                     "also show the frames in tev as they render, on the "
                     "loopback or at the host of a tev URL (an IPv6 host "
                     "goes in brackets, as tev://[::1]; default port: 14158)"),
    cli::ValueOption('\0', "root", "dir", {},
                     "the directory of the run directories, "
                     "<dir>/<scene>/<settings>/<frames> (default: "
                     "renders)"),
    cli::FlagOption('\0', "overwrite",
                    "delete everything in the run directory first"),
    cli::FlagOption('\0', "resume",
                    "continue the suspended or failed run whose "
                    "checkpoint is in the run directory"),
    cli::FlagOption('\0', "stats",
                    "also write each frame's figures to "
                    "stats.<frame>.json in the run directory"),
    cli::FlagOption('\0', "no-checkpoint",
                    "write no checkpoint of the frame in progress"),
    cli::ValueOption('\0', "checkpoint-interval", "duration", {},
                     "how often to write the checkpoint: 90s, 10m, "
                     "2h (default: 10m)"),
    cli::ValueOption('\0', "film-interval", "loopback,network", {},
                     "the seconds between two films of a render node on "
                     "this machine, then on another; one value sets both "
                     "(default: 1,30)"),
    kClusterOption,
    kInterfaceOption,
    kPortOption,
    kClusterTokenFileOption,
    kHelpOption,
};

// `umbra render`, as the parser and the help see it.
inline constexpr cli::CommandSpec kRenderCommand = {
    .name = "render",
    .summary = "Render a scene, on this machine or a cluster",
    .options = kRenderOptions,
    .arguments = "<scene>",
    .argument_choices = {},
};

// Runs `render`, the command `umbra render`, with `global`, umbra's global
// options, whose -q hides the devices it shows. Forks before it starts any
// thread, so it is called before oneTBB starts, and starts it in both
// processes itself. Gives umbra's exit status: 0, 1 or 2, 75 when the run
// is suspended and 130 when it is cancelled; the child of the fork, its
// own.
int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_RENDER_H_
