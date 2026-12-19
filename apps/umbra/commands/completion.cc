// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra completion` prints the script of its shell. See
// apps/umbra/commands/completion.h. The parser has already checked that
// each argument is a shell of kShells. bash is the only one, so the
// command prints bash's script.

#include "commands/completion.h"

#include <format>
#include <print>
#include <span>
#include <string>

#include "bash_completion.h"
#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/error.h"

namespace umbra::commands {

int Completion(const cli::ParsedCommand& completion,
               const cli::CommandSpec& program,
               std::span<const cli::CommandSpec> commands) {
  const auto shells = completion.arguments();
  if (shells.size() != 1) {
    return UsageError(base::core::Error(
        base::core::ErrorCode::kInvalidArgument,
        shells.empty()
            ? std::string("missing the shell; see 'umbra completion -h'")
            : std::format("umbra completion takes one shell, not {}; see "
                          "'umbra completion -h'",
                          shells.size())));
  }
  std::print("{}", cli::FormatBashCompletion(program, commands));
  return kExitSuccess;
}

}  // namespace umbra::commands
