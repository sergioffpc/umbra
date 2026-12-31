// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra help [<command>]` prints a help on stdout. So does -h, before or after
// a command.
//
// The help of umbra gives its usage and commands, then how to choose its
// diagnostics. The help of a command gives its usage and options. Both come
// from the tables of the commands (apps/umbra/command_line.h), which
// apps/umbra/program.h puts together. The command touches neither the hardware
// nor the libraries.

#pragma once

#include <span>
#include <string>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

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

// The help of `program`, whose commands are `commands`. It gives the
// usage and the commands, then how to choose the diagnostics.
[[nodiscard]] std::string ProgramHelp(
    const cli::CommandSpec& program,
    std::span<const cli::CommandSpec> commands);

// Runs `help`, the command line of `umbra help`. It prints the help of
// `program`, or of the one of `commands` that it names. Returns umbra's
// exit status. A name that is not a command is a usage error.
int Help(const cli::ParsedCommand& help, const cli::CommandSpec& program,
         std::span<const cli::CommandSpec> commands);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
