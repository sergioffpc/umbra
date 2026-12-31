// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// All the options and commands of umbra, in tables.
//
// The problem. The parser has to know which commands and options exist. So do
// the help, and the script with which bash completes a command line. With a
// list in each, someone who adds an option may forget one of them.
//
// The solution. Each command declares itself once, as a constant in its own
// file of apps/umbra/commands/. This file puts the constants together: umbra
// with its global options, and the list of its commands. The parser
// (command_line.h), the help and the completion (bash_completion.h) all read
// these tables. So a command added here is parsed, shown and completed alike.

#pragma once

#include <array>

#include "command_line.h"
#include "commands/check.h"
#include "commands/command.h"
#include "commands/completion.h"
#include "commands/denoise.h"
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
inline constexpr std::array<cli::CommandSpec, 10> kCommands = {
    kDevicesCommand, kRenderCommand,     kCheckCommand, kStatsCommand,
    kDenoiseCommand, kEncodeCommand,     kJoinCommand,  kVersionCommand,
    kHelpCommand,    kCompletionCommand,
};

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
