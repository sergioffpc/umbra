// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra completion <shell>`: the script that completes umbra's commands,
// their options and the values of a fixed set in a shell, on stdout, for
// the shell to source (`source <(umbra completion bash)`). bash is the one
// shell; any other is a usage error. The script is generated from the
// commands' tables (apps/umbra/bash_completion.h). It touches neither the
// hardware nor the libraries.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_COMPLETION_H_
#define UMBRA_APPS_UMBRA_COMMANDS_COMPLETION_H_

#include <array>
#include <span>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The shells umbra writes a completion script for.
inline constexpr std::array<std::string_view, 1> kShells = {"bash"};

// `umbra completion`, as the parser and the help see it; the parser
// rejects a shell that is not among kShells.
inline constexpr cli::CommandSpec kCompletionCommand = {
    .name = "completion",
    .summary = "Print the script that completes umbra in a shell",
    .options = kHelpOnly,
    .arguments = "<shell>",
    .argument_choices = kShells,
};

// Runs `completion`, the command `umbra completion` of `program`, whose
// commands are `commands`: prints the script of its one shell. Gives
// umbra's exit status: a usage error when no shell, or more than one, is
// named.
int Completion(const cli::ParsedCommand& completion,
               const cli::CommandSpec& program,
               std::span<const cli::CommandSpec> commands);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_COMPLETION_H_
