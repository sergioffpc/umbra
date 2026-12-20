// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// umbra's command-line tables as a whole: the program with its global
// options, and its commands. Each command is declared in its own file of
// apps/umbra/commands/. The parser, the help and the shell completion read
// these same tables. So a command or an option added to them is parsed,
// shown and completed alike.

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "commands/completion.h"
#include "commands/encode.h"
#include "commands/help.h"
#include "commands/join.h"
#include "commands/list_devices.h"
#include "commands/render.h"
#include "commands/stats.h"
#include "commands/version.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options given before a command.
inline constexpr std::array<cli::OptionSpec, 3> kGlobalOptions = {
    cli::FlagOption('\0', "version", "show the version"),
    kHelpOption,
    cli::FlagOption('q', "quiet", "show errors only"),
};

// umbra itself as the parser and the help see it: its name and its global
// options.
inline constexpr cli::CommandSpec kProgram = {
    .name = "umbra",
    .summary = "umbra, a physically based path tracer.",
    .options = kGlobalOptions,
    .arguments = {},
    .argument_choices = {},
};

// umbra's commands, in the order its help lists them.
inline constexpr std::array<cli::CommandSpec, 8> kCommands = {
    kDevicesCommand, kRenderCommand,  kStatsCommand, kEncodeCommand,
    kJoinCommand,    kVersionCommand, kHelpCommand,  kCompletionCommand,
};

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
