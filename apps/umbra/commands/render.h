// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra render [--devices=cpu0,gpu0] [--settings=<prim>]
// [--frames=<start>..<end>] [--step=<step>] [--display=tev[:host[:port]]]
// [--root=<dir>] [--overwrite | --resume] [--stats] [--no-checkpoint]
// [--checkpoint-interval=<duration>] [--cluster=<name> [--interface=<name>]
// [--port=<port>]] <scene>` chooses among the devices (apps/umbra/devices.h),
// shows them on stderr, and renders each frame of the scene
// (apps/umbra/frames.h) through Hydra, into its run directory
// (include/umbra/resume/run_directory.h): it commits what changed since the
// last to the devices, which build their acceleration structures from it, has
// them render each render product, denoises the color of the products that ask
// for it through Open Image Denoise, on the chosen GPU of the lowest CUDA
// ordinal or else on the CPU, and writes the products as OpenEXR files
// (include/umbra/render/product_file.h); with --stats, it writes each frame's
// figures to a JSON Lines report (apps/umbra/stats_report.h) in the run
// directory. With --display, it also shows the frames in tev as they render
// (apps/umbra/tev.h).
//
// While it renders, it writes a checkpoint of the frame in progress in the
// run directory every 10 minutes, or every --checkpoint-interval, unless
// --no-checkpoint (apps/umbra/checkpoint_thread.h,
// include/umbra/resume/checkpoint_file.h), and deletes it once every
// frame is written. SIGTERM and SIGTSTP suspend the render: its devices
// finish their batches, the checkpoint is written, and umbra exits with 75.
// SIGINT cancels it: its devices finish their batches, nothing of the
// frame in progress is written, the checkpoint is deleted, and umbra exits
// with 130. A second signal ends umbra at once, with 1, leaving the last
// periodic checkpoint (include/umbra/delegate/checkpoint.h). --resume
// continues the run whose checkpoint is in the run directory, once it is
// known to be the same run (include/umbra/resume/resume.h): it skips the
// frames written before the checkpoint, renders only the samples the
// checkpoint's frame in progress does not hold, and appends to the report.
//
// With --cluster=<name>, it is also the coordinator of that cluster: it
// listens for workers (include/umbra/cluster/tcp_transport.h), claims and
// announces the cluster's name by mDNS while it renders, refusing to start
// when another machine has it, and withdraws it when the run ends
// (include/umbra/discovery/announcer.h); its workers render as one more
// device (include/umbra/remote/workers.h), and --devices=none leaves the
// render to them. --interface=<name> limits the announcement and the
// listening socket to one network interface; --port=<port> names the port
// the coordinator listens on, which the system chooses otherwise.
//
// The render itself belongs to the render delegate, which syncs the stage
// into host copies and commits them to every device (see
// src/delegate/hydra.h); the devices render each product in sample passes
// (see include/umbra/device/pass_counter.h), the render vars it holds are
// described in include/umbra/render/render_vars.h and the denoise in
// include/umbra/render/denoiser.h.
//
// 1. Check its options and scene before anything slow, so a usage error
//    costs nothing.
// 2. Initialize the libraries, read the hardware and resolve the chosen
//    devices. Read the render's plan from the scene's layers, without their
//    payloads: its frames, refused when there are several and a product's
//    name has no frame token, and its run directory, refused when it holds
//    files without --overwrite or --resume, or holds no checkpoint with
//    --resume. Show the devices, with --cluster listen for
//    workers and claim the cluster's name, so that a name taken stops the
//    render before anything slow, create the devices and, with --cluster,
//    start accepting workers as the render's last device.
// 3. Open a render session on the scene with those devices and the tev
//    display, if any. Only then, once everything that can fail before a
//    frame renders has succeeded, empty the run directory for --overwrite,
//    or create it, unless --resume, and open the report of --stats in it,
//    if asked for, appended to with --resume, so that a run that cannot
//    start leaves the previous one's files as they were. From then on,
//    SIGINT, SIGTERM and SIGTSTP ask the run to stop. The stage's layers
//    are digested, for the checkpoints and for --resume, which reads the
//    checkpoint, refuses it, as a usage error, when the run is not the
//    same, and hands its frame in progress to the session. The
//    checkpoints' thread, unless --no-checkpoint, writes a checkpoint every
//    interval.
// 4. Render and write each frame's products in turn, from the
//    checkpoint's with --resume, stopping at the first
//    failure or once the run is asked to stop. Each frame ends with its
//    summary line and its line of the report, and a render of several
//    frames with the render's summary line
//    (docs/adr/0023-phases-are-timed-and-reported.md). A run that completes
//    deletes its checkpoint; one that suspends writes it once more, its
//    devices stopped; one cancelled deletes it. The cluster's announcement
//    is withdrawn as the render returns, whether it succeeded or not.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_RENDER_H_
#define UMBRA_APPS_UMBRA_COMMANDS_RENDER_H_

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// --cluster of `render`; `worker` has its own, which names the cluster to
// render for.
inline constexpr cli::OptionSpec kClusterOption =
    cli::ValueOption('\0', "cluster", "name", {},
                     "the cluster to be the coordinator of, announced by mDNS");

// --port, taken by `render` alone: workers find the port by mDNS.
inline constexpr cli::OptionSpec kPortOption = cli::ValueOption(
    '\0', "port", "port", {},
    "the TCP port to listen on for the workers of --cluster, from 1 to "
    "65535 (default: one the system chooses)");

// The options of `umbra render`; their values are checked by the functions
// that read them (ResolveDevices, ParseFrames, ParseStep, ParseDisplay,
// PrepareRunDirectory, ParseRunOptions, ParseClusterOptions).
inline constexpr std::array<cli::OptionSpec, 15> kRenderOptions = {
    cli::ValueOption('\0', "devices", "list", {},
                     "the devices to render on, or none for the "
                     "workers of --cluster alone (default: all)"),
    cli::ValueOption('\0', "settings", "prim", {},
                     "the RenderSettings prim to render with "
                     "(default: the stage's)"),
    cli::ValueOption('\0', "frames", "start..end", {},
                     "the time codes to render, both included, or one "
                     "(default: the stage's start to end)"),
    cli::ValueOption('\0', "step", "step", {},
                     "the time codes between two frames (default: 1)"),
    cli::ValueOption('\0', "display", "tev[:host[:port]]", {},
                     "also show the frames in tev as they render "
                     "(an IPv6 host goes in brackets, as [::1]; "
                     "default port: 14158)"),
    cli::ValueOption('\0', "root", "dir", {},
                     "the directory of the run directories, "
                     "<dir>/<scene>/<settings> (default: renders)"),
    cli::FlagOption('\0', "overwrite",
                    "delete everything in the run directory first"),
    cli::FlagOption('\0', "resume",
                    "continue the suspended or failed run whose "
                    "checkpoint is in the run directory"),
    cli::FlagOption('\0', "stats",
                    "also write each frame's figures to stats.jsonl "
                    "in the run directory"),
    cli::FlagOption('\0', "no-checkpoint",
                    "write no checkpoint of the frame in progress"),
    cli::ValueOption('\0', "checkpoint-interval", "duration", {},
                     "how often to write the checkpoint: 90s, 10m, "
                     "2h (default: 10m)"),
    kClusterOption,
    kInterfaceOption,
    kPortOption,
    kHelpOption,
};

// `umbra render`, as the parser and the help see it.
inline constexpr cli::CommandSpec kRenderCommand = {
    .name = "render",
    .summary = "Render a scene on the chosen devices",
    .options = kRenderOptions,
    .arguments = "<scene>",
    .argument_choices = {},
};

// Runs `render`, the command `umbra render`, with `global`, umbra's global
// options, whose -q hides the devices it shows. Gives umbra's exit status:
// 0, 1 or 2, 75 when the run is suspended and 130 when it is cancelled.
int Render(const cli::ParsedCommand& global, const cli::ParsedCommand& render);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_RENDER_H_
