// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's tables as a whole: the program with its global options, and its
// commands, each declared in its own file of apps/umbra/commands/. The
// parser, the help and the shell completion read these same tables, so a
// command or an option added to them is parsed, shown and completed
// alike.

#ifndef UMBRA_APPS_UMBRA_PROGRAM_H_
#define UMBRA_APPS_UMBRA_PROGRAM_H_

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "commands/completion.h"
#include "commands/encode.h"
#include "commands/help.h"
#include "commands/list_devices.h"
#include "commands/render.h"
#include "commands/render_node.h"
#include "commands/version.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options given before a command.
inline constexpr std::array<cli::OptionSpec, 3> kGlobalOptions = {
    cli::FlagOption('\0', "version", "show the version"),
    kHelpOption,
    cli::FlagOption('q', "quiet", "show errors only"),
};

// umbra itself, as the parser and the help see it: its name and global
// options.
inline constexpr cli::CommandSpec kProgram = {
    .name = "umbra",
    .summary = "umbra, a physically based path tracer.",
    .options = kGlobalOptions,
    .arguments = {},
    .argument_choices = {},
};

// umbra's commands, in the order its help lists them.
inline constexpr std::array<cli::CommandSpec, 7> kCommands = {
    kDevicesCommand, kRenderCommand, kEncodeCommand,     kRenderNodeCommand,
    kVersionCommand, kHelpCommand,   kCompletionCommand,
};

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_PROGRAM_H_
