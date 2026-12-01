// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra help [<command>]`, or -h before or after a command: the help of
// umbra, its usage and commands then how to choose its diagnostics, or the
// help of one command, its usage and options, on stdout. Both are
// generated from the commands' tables (apps/umbra/command_line.h), which
// apps/umbra/main.cc gathers. It touches neither the hardware nor the
// libraries.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_HELP_H_
#define UMBRA_APPS_UMBRA_COMMANDS_HELP_H_

#include <span>
#include <string>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// `umbra help`, as the parser and the help see it.
inline constexpr cli::CommandSpec kHelpCommand = {
    .name = "help",
    .summary = "Display help information about umbra",
    .options = kHelpOnly,
    .arguments = "[<command>]",
    .argument_choices = {},
};

// The help of `program`, whose commands are `commands`: its usage and
// commands, then how to choose its diagnostics.
[[nodiscard]] std::string ProgramHelp(
    const cli::CommandSpec& program,
    std::span<const cli::CommandSpec> commands);

// Runs `help`, the command `umbra help` of `program`, whose commands are
// `commands`: the help of umbra, or of the command it names. Gives umbra's
// exit status: a usage error for a name that is no command.
int Help(const cli::ParsedCommand& help, const cli::CommandSpec& program,
         std::span<const cli::CommandSpec> commands);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_HELP_H_
