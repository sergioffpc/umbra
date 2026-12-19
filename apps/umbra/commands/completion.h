// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra completion <shell>` prints a completion script on stdout. The
// shell sources the script (`source <(umbra completion bash)`). The script
// then completes umbra's commands, their options, and values from a fixed
// set. bash is the only shell, and any other is a usage error. The script
// comes from the commands' tables (apps/umbra/bash_completion.h). The
// command touches neither the hardware nor the libraries.

#pragma once

#include <array>
#include <span>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The shells umbra writes a completion script for.
inline constexpr std::array<std::string_view, 1> kShells = {"bash"};

// `umbra completion`, as the parser and the help see it. The parser
// rejects a shell that is not in kShells.
inline constexpr cli::CommandSpec kCompletionCommand = {
    .name = "completion",
    .summary = "Print the script that completes umbra in a shell",
    .options = kHelpOnly,
    .arguments = "<shell>",
    .argument_choices = kShells,
};

// Runs `completion`, the command line of `umbra completion`, and prints
// the script of its one shell. `program` and `commands` are the tables the
// script completes. Returns umbra's exit status. Naming no shell, or more
// than one, is a usage error.
int Completion(const cli::ParsedCommand& completion,
               const cli::CommandSpec& program,
               std::span<const cli::CommandSpec> commands);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
