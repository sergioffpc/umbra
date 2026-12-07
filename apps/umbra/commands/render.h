// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra render [--devices=cpu0,gpu0 | --devices=none] [--settings=<prim>]
// [--frames=<start>..<end>] [--step=<step>] [--display=tev[://host[:port]]]
// [--root=<dir>] [--cluster=<name> [--interface=<name>] [--port=<port>]
// [--cluster-token-file=<path>]] [--dry-run] <scene>` renders
// each frame of the scene (apps/umbra/frames.h) into its run directory
// (include/umbra/resume/run_directory.h), as the coordinator of a
// distributed render (include/umbra/coordinator/coordinator.h), on one
// machine and on a cluster alike: it reads the render settings without
// Hydra, hands out the sample passes of each product frame to its render
// nodes, folds the partial films they send back, denoises the products
// that ask for it through Open Image Denoise, on the CPU, and writes them
// as OpenEXR files (include/umbra/render/product_file.h), and each frame's
// figures to a JSON file of its own (apps/umbra/stats_report.h) in the run
// directory. With --display, it
// also shows the frames in tev as they render (apps/umbra/tev.h).
//
// The render nodes render. `umbra render` forks one of its own, on the
// devices --devices names (apps/umbra/devices.h), all by default, which
// opens the stage itself, syncs and commits each frame through Hydra on its
// devices and renders the passes it is handed
// (apps/umbra/commands/join.h); the two are two processes, which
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
// (`umbra join`) find it and join at any time, each accepted only
// once the stage it opened is the coordinator's. --interface=<name> limits
// the announcement and the listening socket to one network interface;
// --port=<port> names the port the coordinator listens on, which the system
// chooses otherwise. The coordinator always listens on the loopback too.
// With a cluster token, of --cluster-token-file or UMBRA_CLUSTER_TOKEN, it
// accepts only the render nodes that prove they hold the same, and proves
// it holds it to each (include/umbra/cluster/token.h); its own render node
// holds it too. With --cluster and no token, it warns that any machine
// that reaches it can join.
// The coordinator chooses how often each render node sends a partial film
// (include/umbra/coordinator/film_interval.h).
//
// The run directory's contents decide what the run does
// (include/umbra/resume/run_directory.h): a missing or empty one renders
// from the first frame, one that holds a checkpoint resumes from it, and
// any other is refused, with an error that says to remove it.
//
// While it renders, the coordinator writes a checkpoint of the frame in
// progress in the run directory every 15 minutes, and deletes it once every
// frame is written. SIGTERM and SIGTSTP (Ctrl-Z) suspend the render: the
// coordinator hands out no more passes and asks every render node to leave,
// their films sent, then writes the checkpoint, says that running the same
// command again resumes the run, and umbra exits with 75. A first SIGINT
// (Ctrl-C) cancels nothing: the progress line asks for a second within
// 5 s, counting down, or one log line does off a terminal; a second within
// them cancels the render: nothing of the frame in progress is written,
// the checkpoint is deleted, and umbra exits with 130
// (include/umbra/coordinator/cancel_confirmation.h). Once the render
// suspends or cancels, SIGINT, SIGTERM and SIGTSTP change nothing, and
// each says "already suspending; Ctrl-\ ends at once", or "already
// cancelling"; only SIGQUIT (Ctrl-\) ends umbra at once
// (apps/umbra/thread_stacks.h). The render node of the fork ignores these
// signals: the coordinator alone acts on them
// (include/umbra/render/checkpoint.h).
//
// When the run directory holds a checkpoint, the coordinator first checks
// that the checkpoint is of this same run (include/umbra/resume/resume.h).
// If it is not, or cannot be read, umbra refuses to render, keeps the
// checkpoint, and says to remove the run directory. If it is, the render
// skips the frames written before the checkpoint, has the render nodes
// render only the samples the checkpoint's frame does not hold, and
// replaces the stats file of that frame.
//
// With --dry-run, it checks the render without rendering it: it reads the
// render's plan as step 4 below does, from the scene's layers without their
// payloads, makes every check a render makes before it reads its run
// directory, and prints on stdout one line of JSON with what it resolved:
//   {"scene":"shot010","settings":"final",
//    "directory":"/mnt/renders/shot010/final","frames":[1.0,2.0,3.0]}
// `directory` is the settings' directory, absolute, the parent of the run
// directories; `frames` are the time codes the run would render, after
// --step, the stage's range without --frames, and [null] for the default
// time alone. It writes nothing, creates no directory, and does not look at
// the run directory: a render farm reads its tasks' run directories itself
// (docs/adr/0056-a-tasks-run-directory-decides-its-state.md). It forks no
// render node, claims no cluster, and leaves --devices to the machine that
// renders. It exits with 0 when the render would start, and 2, with the
// error a render would report, when it would not.
//
// 1. Check its options before anything slow, so a usage error costs
//    nothing: --devices=none without --cluster among them.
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
//    directory, classified as empty or resumable, or refused when it holds
//    files and no checkpoint. With --cluster, claim the cluster's name, so
//    that a name taken stops the render before anything slow.
// 5. Only then, create the run directory, if it is missing, and the
//    report in it. From then on, SIGTERM and SIGTSTP ask the run to
//    suspend, and SIGINT to cancel, which a second SIGINT confirms.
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

// --cluster of `render`; `join` has its own, which names the
// cluster to join.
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
// ClassifyRunDirectory, ParseClusterOptions).
inline constexpr std::array<cli::OptionSpec, 12> kRenderOptions = {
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
    kClusterOption,
    kInterfaceOption,
    kPortOption,
    kClusterTokenFileOption,
    cli::FlagOption('\0', "dry-run",
                    "check the render without rendering it, and print what "
                    "it would render as one line of JSON"),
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
