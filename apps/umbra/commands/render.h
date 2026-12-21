// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra render [--devices=cpu0,gpu0 | --devices=none]
// [--render-settings=<name>] [--frames=<start>..<end>] [--step=<step>]
// [--display=tev[://host[:port]]] [--root=<dir>] [--cluster=<name>
// [--interface=<name>] [--port=<port>]
// [--cluster-token-file=<path>]] [--dry-run] <scene>` renders each frame of
// the scene (apps/umbra/frames.h) into its run directory
// (include/umbra/coordinator/directory/run_directory.h). It is the coordinator
// node of a distributed render
// (include/umbra/coordinator/run/coordinator_node.h), on one machine and on a
// cluster alike. The coordinator node:
// - reads the render settings without Hydra;
// - hands out the sample passes of each product frame to its render nodes;
// - folds the partial films they send back;
// - denoises the products that ask for it, with Open Image Denoise on the
//   CPU;
// - writes the products as OpenEXR files
//   (include/umbra/coordinator/image/product_file.h);
// - writes each frame's figures to a JSON file of its own in the run
//   directory (apps/umbra/stats_report.h).
//
// With --display, the coordinator node also shows the frames in tev as they
// render (apps/umbra/tev.h).
//
// The render nodes render. `umbra render` forks a render node of its own,
// on the devices that --devices names (apps/umbra/devices.h), all by
// default. That render node opens the stage itself. It syncs and commits
// each frame through Hydra on its devices, and renders the passes it is
// handed (apps/umbra/commands/join.h). The coordinator node and its render node
// are two processes that share no memory. They talk over TCP on the
// loopback, as a render node on another machine talks over the network
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).
// --devices=none forks no render node. The coordinator node then renders only
// with the render nodes that join it, which needs --cluster.
//
// With --cluster=<name>, umbra render is the coordinator node of that cluster.
// While it renders, it claims and announces the cluster's name by mDNS
// (include/umbra/network/discovery/announcer.h). It refuses to start when
// another machine holds the name, and it withdraws the name when the run ends.
// The render nodes of the cluster (`umbra join`) find the coordinator node, and
// join at any time. The coordinator node accepts a render node only when the
// stage the render node opened has the coordinator node's stage identity.
//
// --interface=<name> limits the announcement and the listening socket to
// one network interface. --port=<port> names the port the coordinator node
// listens on, and the system chooses one otherwise. The coordinator node always
// listens on the loopback too. The coordinator node chooses how often each
// render node sends a partial film
// (include/umbra/coordinator/run/film_interval.h).
//
// A cluster token comes from --cluster-token-file or UMBRA_CLUSTER_TOKEN
// (include/umbra/network/transport/token.h). With one, the coordinator node
// accepts only the render nodes that prove they hold the same cluster token.
// The coordinator node proves it holds the cluster token to each of them. Its
// own render node holds the cluster token too. With --cluster and no cluster
// token, the coordinator node warns that any machine that reaches it can join.
//
// The run directory's contents decide what the run does
// (include/umbra/coordinator/directory/run_directory.h):
// - a missing or empty run directory renders from the first frame;
// - a run directory that holds a checkpoint resumes from it;
// - any other run directory is refused, with an error that says to remove
//   it.
//
// While it renders, the coordinator node writes a checkpoint of the frame in
// progress in the run directory every 15 minutes. It deletes the
// checkpoint once every frame is written. The signals act as follows
// (include/umbra/coordinator/run/cancel_confirmation.h):
// - SIGTERM and SIGTSTP (Ctrl-Z) suspend the render. The coordinator node hands
//   out no more passes, and asks every render node to leave with its
//   partial films sent. Then it writes the checkpoint, and says that the
//   same command resumes the run. umbra exits with 75.
// - A first SIGINT (Ctrl-C) cancels nothing. The progress line asks for a
//   second SIGINT within 5 s, and counts down. Off a terminal, one log line
//   asks instead.
// - A second SIGINT within those 5 s cancels the render. Nothing of the
//   frame in progress is written, the checkpoint is deleted, and umbra
//   exits with 130.
// - Once the render suspends or cancels, SIGINT, SIGTERM and SIGTSTP change
//   nothing. Each prints "already suspending" or "already cancelling",
//   followed by "Ctrl-\ ends at once".
// - SIGQUIT (Ctrl-\) alone ends umbra at once
//   (apps/umbra/thread_stacks.h).
//
// The render node of the fork ignores these signals, and the coordinator node
// alone acts on them (include/umbra/coordinator/checkpoint/checkpoint.h).
//
// When the run directory holds a checkpoint, the coordinator node first checks
// that the checkpoint is of this same run
// (include/umbra/coordinator/checkpoint/resume.h). If it is not, or cannot be
// read, umbra refuses to render and keeps the checkpoint. It says to remove the
// run directory. If the checkpoint is of this run, the render resumes:
// - it skips the frames written before the checkpoint;
// - the render nodes render only the samples that the checkpoint's frame
//   lacks;
// - the stats file of that frame is replaced.
//
// With --dry-run, umbra render checks the render without rendering it. It
// reads the render's plan as step 4 below does, from the scene's layers
// without their payloads. It makes every check that a render makes before
// it reads its run directory. Then it prints one line of JSON on stdout
// with what it resolved:
//
//   {"schema":1,"scene":"shot010","settings":"final",
//    "directory":"/mnt/renders/shot010/final","frames":[1.0,2.0,3.0]}
//
// `directory` is the settings' directory, as an absolute path. It is the
// parent of the run directories. `frames` holds the time codes the run
// would render, after --step. Without --frames, they span the stage's
// range. [null] stands for the default time alone.
//
// A dry run writes nothing, creates no directory, and does not look at the
// run directory. A render farm reads its tasks' run directories itself
// (docs/adr/0056-a-tasks-run-directory-decides-its-state.md). A dry run
// forks no render node and claims no cluster. It leaves --devices to the
// machine that renders. It exits with 0 when the render would start. It
// exits with 2 when the render would not, with the error that a render
// would report. It exits with 1 when the libraries fail to initialize.
//
// 1. Check the options before anything slow, so that a usage error costs
//    nothing. --devices=none without --cluster is one such error
//    (apps/umbra/commands/render_request.cc).
// 2. Open the listening sockets. Without --cluster, the coordinator node
//    listens on the loopback alone. With --cluster, it listens on the loopback
//    and on --interface's address, or on every address. It also opens the mDNS
//    sockets of its announcement.
// 3. Fork, unless --devices=none, before anything starts a thread. The
//    child closes the sockets, ignores the terminal's signals and runs the
//    render node. The render node connects over the loopback, and ends
//    once its connection closes. When the coordinator node draws its
//    progress on a terminal, the child's stderr is a pipe, opened before
//    the fork. The coordinator node relays it from then on: it writes each
//    line of its render node above its progress line
//    (apps/umbra/stderr_relay.h).
// 4. Start oneTBB and initialize the libraries. Show the devices of the own
//    render node. Read the render's plan from the scene's layers, without
//    their payloads (apps/umbra/commands/run_plan.cc, which also prints the
//    plan for --dry-run):
//    a. The plan holds the frames. With several frames, a product's name
//       without a frame token is refused.
//    b. The plan holds the run directory, classified as empty or
//       resumable. A run directory with files and no checkpoint is refused.
//    c. With --cluster, the coordinator node claims the cluster's name. So a
//       name that another machine holds stops the render before anything
//       slow.
// 5. Create the run directory, if it is missing, and the report in it.
//    From then on, SIGTERM and SIGTSTP ask the run to suspend. SIGINT asks
//    it to cancel, and a second SIGINT confirms.
// 6. Coordinate the run, frame after frame. The coordinator node writes each
//    frame's stats file as it makes the frame's report. It logs each
//    frame's summary line, and the cluster map at the end
//    (docs/adr/0023-phases-are-timed-and-reported.md). A run that completes
//    deletes its checkpoint. A run that suspends writes its checkpoint. A
//    cancelled run deletes its checkpoint. As the render returns, with
//    success or not, the coordinator node withdraws the cluster's announcement
//    and reaps the render node of the fork. Then it writes what that render
//    node wrote last on the pipe.
// 7. Name the command that shows the stats report, once a frame's stats
//    file is written: `umbra stats <scene>`, with the --render-settings and
//    --root of the render (apps/umbra/commands/stats.h).

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The --cluster of `render`, which names the cluster to coordinate.
// `join` has its own --cluster, which names the cluster to join.
inline constexpr cli::OptionSpec kClusterOption = cli::ValueOption(
    '\0', "cluster", "name", {},
    "the cluster to be the coordinator node of, announced by mDNS");

// --port, which `render` alone takes. Render nodes find the port by mDNS.
inline constexpr cli::OptionSpec kPortOption = cli::ValueOption(
    '\0', "port", "port", {},
    "the TCP port to listen on for the render nodes of --cluster, from 1 "
    "to 65535 (default: one the system chooses)");

// The options of `umbra render`. The functions that read the values also
// check them (ResolveDevices, ParseFrames, ParseStep, ParseDisplay,
// ClassifyRunDirectory, ParseClusterOptions).
inline constexpr std::array<cli::OptionSpec, 12> kRenderOptions = {
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices of its own render node, all, or none for "
                     "the render nodes of --cluster alone (default: all)"),
    cli::ValueOption('\0', "render-settings", "name", {},
                     "the name of the RenderSettings prim to render with, "
                     "final for /Render/final (default: the stage's)"),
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
                     "output)"),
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

// Runs `render`, the command line of `umbra render`. `global` holds
// umbra's global options. Its -q hides the devices that the command shows.
// Render forks before it starts any thread. So the caller calls it before
// oneTBB starts, and Render starts oneTBB in both processes itself.
// Returns umbra's exit status: 0, 1 or 2, 75 when the run is suspended,
// and 130 when it is cancelled. In the child of the fork, it returns the
// child's own exit status.
int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
