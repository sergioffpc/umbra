// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra render` renders each frame of a scene into image files:
//
//   umbra render [--devices=all,<cpu|gpu> | --devices=none,<cpu|gpu>
//                 | --devices=<name>[,<name>...]]
//                [--render-settings=<name>] [--frames=<start>..<end>]
//                [--step=<step>] [--to-pass=<pass>]
//                [--crop=<width>x<height>+<x>+<y>]
//                [--display=tev[://host[:port]]]
//                [--root=<dir>]
//                [--cluster=<name> [--interface=<name>] [--port=<port>]
//                 [--cluster-token-file=<path>]]
//                [--dry-run] <scene>
//
// This file owns how the command makes two processes of itself, what each
// signal does to a render, and what a dry run is.
//
// Two processes. A render may use one machine or many. Every machine has to
// render, and one has to share out the work and write the files. If one process
// did both, umbra would need one way to give work to its own devices, and
// another for those of other machines. So `umbra render` always does it in the
// second way. It forks: the operating system makes a second process, the child,
// as a copy of the first, the parent:
//
//   parent: the coordinator node        child: a render node
//   reads the render settings           opens the stage
//   hands out sample passes      ─────▶ renders them on its devices
//   joins the results, denoises  ◀───── sends partial films
//   writes the images
//                TCP over the machine's loopback
//
// The two share no memory. They talk over TCP on the loopback, the network
// address by which a machine reaches itself. A render node on another machine
// talks the same way over the network
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). These
// files explain the two sides:
//
// - the coordinator node: include/umbra/coordinator/run/coordinator_node.h. It
//   reads the render settings without Hydra. It denoises with Open Image
//   Denoise, on the CPU. It writes the products as OpenEXR files
//   (include/umbra/coordinator/image/product_file.h) into the run directory
//   (include/umbra/coordinator/directory/run_directory.h). It writes the
//   figures of each frame to a JSON file there (apps/umbra/stats_report.h).
//   With --display, it also shows the frames in tev as they render
//   (apps/umbra/tev.h);
// - the render node: apps/umbra/commands/join.h, which says how the child
//   differs from `umbra join`. It renders on the devices that --devices names
//   (apps/umbra/devices.h), every CPU node by default.
//
// One kind of device. --devices also says whether the run renders on CPU
// devices or on GPU devices. It never renders on both
// (include/umbra/contract/metric/device_kind.h). The coordinator node tells the
// kind to each render node that joins, and one of the other kind takes no part.
// A render on CPUs that leaves a usable GPU of the machine idle ends with a
// hint that says so.
//
// --devices=none,cpu or none,gpu forks no render node. The coordinator node
// then renders only with the render nodes that join it, which needs --cluster.
//
// A cluster. With --cluster=<name>, umbra render is the coordinator node of
// that cluster, and render nodes of other machines (`umbra join`) may join at
// any time:
//
// - While it renders, it claims and announces the cluster's name by mDNS
//   (include/umbra/network/discovery/announcer.h). It refuses to start when
//   another machine holds the name. It withdraws the name when the run ends.
// - It accepts a render node only when the stage that the render node opened
//   has the coordinator node's stage identity
//   (include/umbra/contract/provenance/stage_identity.h). Otherwise one image
//   could mix two versions of a scene.
// - --interface=<name> limits the announcement and the listening socket to one
//   network interface. --port=<port> chooses the port to listen on, and
//   otherwise the system does. The coordinator node always listens on the
//   loopback too.
// - A cluster token, from --cluster-token-file or UMBRA_CLUSTER_TOKEN, keeps
//   other machines out (include/umbra/network/transport/token.h). The
//   coordinator node and each render node prove to each other that they hold
//   the same one. The child holds it too. Without a token, the coordinator node
//   warns that any machine that reaches it can join.
// - It chooses how often each render node sends a partial film
//   (include/umbra/coordinator/run/film_interval.h).
//
// Checkpoints. A render may take hours, so a crash must not lose all of it.
// Every 15 minutes, the coordinator node writes the frame in progress to a
// checkpoint in the run directory
// (include/umbra/coordinator/checkpoint/checkpoint.h). Each frame has a file of
// its own, `checkpoint.<frame>`, which is deleted once the frame is finished.
// The contents of the run directory decide what the next run does:
//
// - a missing or empty run directory renders from the first frame;
// - a run directory that holds a checkpoint resumes the run;
// - any other run directory is refused, with an error that says to remove it.
//
// To resume, the coordinator node first checks that every checkpoint is of this
// same run (include/umbra/coordinator/checkpoint/resume.h). If one is not, or
// cannot be read, umbra refuses to render and keeps them all. If they are, the
// render skips the frames that have their images and no checkpoint. It renders
// only the samples that the checkpoint of a frame lacks.
//
// To a pass. A sequence may take days, and someone wants to see all of it
// before that, even with noise. With --to-pass=64, the run stops each frame
// after its pass 64, and goes on with the next. Each frame then has a
// checkpoint and its images so far, under their final names:
//
//   umbra render --to-pass=64 shot010.usda     every frame, with noise
//   umbra encode shot010.usda                  a movie to review
//   umbra render shot010.usda                  the rest of every frame
//
// The number counts from the first pass of the frame, whatever the run finds
// done. The option is no part of what the run is, so a run may go on with
// another number, or without it. When a frame has passes left at the end, umbra
// says so and exits with 3.
//
// A crop. A look at one part of a frame need not wait for the whole frame.
// With --crop=256x256+812+440, every product renders only the rectangle of 256
// × 256 pixels whose top left pixel is (812, 440). The pixels count in the
// resolution of the render settings, from the top left of the image, as
// oiiotool writes them, and an offset may be negative
// (include/umbra/contract/product/crop.h). Each product renders the part of
// its own data window that the crop covers too. A product that the crop leaves
// without a pixel does not render, and a warning says so. A crop that leaves
// every product without a pixel is refused before the stage opens in Hydra.
// The run writes into a run directory of its own, whose name ends in
// .crop-256x256+812+440, so a crop never resumes or overwrites the whole
// frames (include/umbra/coordinator/directory/run_directory.h). Each pixel of
// a crop gets the values that the whole frame gives it, within float rounding,
// as long as the frame is not guided: path guiding learns from the whole data
// window anyway, so its field differs from run to run as any guided render's.
//
// Signals. A signal is a message that the operating system sends to a process,
// for a key such as Ctrl-C or for the command kill. A user has to be able to
// stop a render and keep the work, or to give it up, and not to give it up by
// mistake:
//
// - SIGTERM and SIGTSTP (Ctrl-Z) suspend the render. The coordinator node hands
//   out no more passes, and asks every render node to leave with its partial
//   films sent. Then it writes the checkpoint of the frame in progress and its
//   images so far, and says that the same command resumes the run. umbra exits
//   with 75.
// - A first SIGINT (Ctrl-C) cancels nothing. The progress line asks for a
//   second SIGINT within 5 s, and counts down. Off a terminal, one log line
//   asks instead.
// - A second SIGINT in time cancels the render. Nothing more is written of the
//   frame in progress, nothing is deleted, and umbra exits with 130.
//   include/umbra/coordinator/run/cancel_confirmation.h owns this rule, and its
//   exceptions.
// - Once the render suspends or cancels, SIGINT, SIGTERM and SIGTSTP change
//   nothing. Each prints "already suspending" or "already cancelling", followed
//   by "Ctrl-\ ends at once".
// - SIGQUIT (Ctrl-\) alone ends umbra at once (apps/umbra/thread_stacks.h).
//
// The coordinator node alone acts on the first three signals, and the child
// ignores them.
//
// The dry run. A render farm wants to know that a job can start before it
// queues it. With --dry-run, umbra render checks the render without rendering
// it. It reads the render's plan as step 4 below does, and makes every check
// that a render makes before it reads its run directory. Then it prints one
// line of JSON on stdout with what it resolved, such as this one, broken here
// to fit:
//
//   {"version":"0.5.0","commit":"0fcdbdb02ceb9c4e1d2a7b3f8e6d5c4b3a291807",
//    "scene":"shot010","settings":"final",
//    "directory":"/mnt/renders/shot010/final","frames":[1.0,2.0,3.0],
//    "checkpoints":{"1-24":"gpu"}}
//
// - `version` and `commit` are umbra's build (include/umbra/base/core/build.h),
//   with the commit in full.
// - `scene` is the scene file's name without its extension, and `settings` the
//   name of the RenderSettings prim.
// - `directory` is the settings' directory, as an absolute path. It is the
//   parent of the run directories.
// - `frames` holds the time codes the run would render, after --step. Without
//   --frames, they span the stage's range. [null] stands for the default time
//   alone.
// - `checkpoints` holds the run directories of the settings' directory that
//   have a checkpoint, each with the kind of device of its run: "cpu" or "gpu".
//   The kind is null when no checkpoint there can be read or says it.
//
// A dry run writes nothing, creates no directory, forks no render node and
// claims no cluster. It refuses no run directory, since a render farm reads
// those of its tasks itself
// (docs/adr/0056-a-tasks-run-directory-decides-its-state.md). The farm cannot
// read a checkpoint, whose format is umbra's own, so the line gives the kinds
// (docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md). It refuses a
// malformed --devices, and leaves it to the machine that renders to have the
// devices. It exits with 0 when the run resolves. It exits with 2 when the run
// does not, with the error reported, also for a scene that cannot be read,
// where a render exits with 1. It exits with 1 when the libraries fail to
// initialize, the settings' directory cannot be read, or the line fails to
// serialize.
//
// The steps of a render:
//
// 1. Check the options before anything slow, so that a usage error costs
//    nothing. --devices=none,cpu without --cluster is one such error
//    (apps/umbra/commands/render_request.cc).
// 2. Open the listening sockets. Without --cluster, the coordinator node
//    listens on the loopback alone. With --cluster, it listens on the loopback
//    and on --interface's address, or on every address. It also opens the mDNS
//    sockets of its announcement.
// 3. Fork, unless --devices asks for no device. The fork comes before anything
//    starts a thread, as apps/umbra/commands/render.cc explains. The child
//    closes the sockets, ignores the signals above and runs the render node. It
//    connects over the loopback, and ends once its connection closes. When the
//    coordinator node draws its progress on a terminal, it writes the lines of
//    the child too, above its progress line (apps/umbra/stderr_relay.h).
// 4. Start oneTBB and initialize the libraries. Show the devices of the child.
//    Read the render's plan from the scene's layers, without their payloads
//    (apps/umbra/commands/run_plan.h):
//    a. The plan holds the frames. A run is refused when two of its frames
//       give a product the same file name, as without a frame token.
//    b. The plan holds the run directory, classified as empty or resumable. A
//       run directory with files and no checkpoint is refused.
//    c. With --cluster, the coordinator node then claims the cluster's name. So
//       a name that another machine holds stops the render before anything
//       slow.
// 5. Create the run directory, if it is missing, and the report in it. From
//    then on, the signals act as above. Before, they end umbra as they end any
//    program.
// 6. Coordinate the run, frame after frame. The coordinator node writes each
//    frame's stats file as it makes the frame's report. It logs each frame's
//    summary, and the cluster map at the end
//    (docs/adr/0023-phases-are-timed-and-reported.md). As
//    the render returns, with success or not, the coordinator node withdraws
//    the cluster's announcement and waits for the child to end. Then it writes
//    what the child wrote last.
// 7. Name the command that shows the figures, once a frame's stats file is
//    written: `umbra stats <scene>`, with the --render-settings and --root of
//    the render (apps/umbra/commands/stats.h).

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
// check them (ParseDevices, ParseFrames, ParseStep, ParseCrop, ParseDisplay,
// ClassifyRunDirectory, ParseClusterOptions).
inline constexpr std::array<cli::OptionSpec, 14> kRenderOptions = {
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices of its own render node, of one kind: "
                     "all,cpu, all,gpu, names, or none,cpu or none,gpu for "
                     "the render nodes of --cluster alone (default: all,cpu)"),
    cli::ValueOption('\0', "render-settings", "name", {},
                     "the name of the RenderSettings prim to render with, "
                     "final for /Render/final (default: the stage's)"),
    cli::ValueOption('\0', "frames", "start..end", {},
                     "the time codes to render, both included, or one "
                     "(default: the stage's start to end)"),
    cli::ValueOption('\0', "to-pass", "pass", {},
                     "stop each frame after this many passes, with its images "
                     "so far, for the same command to finish later (default: "
                     "render every pass)"),
    cli::ValueOption('\0', "crop", "WxH+X+Y", {},
                     "render only this rectangle of the image: its width and "
                     "height, then its left and top pixel, in pixels of the "
                     "render settings' resolution (default: the whole image)"),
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
// Returns umbra's exit status: 0, 1 or 2, 3 when --to-pass leaves a frame
// unfinished, 75 when the run is suspended,
// and 130 when it is cancelled. In the child of the fork, it returns the
// child's own exit status.
int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
