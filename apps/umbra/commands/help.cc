// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra help` shows the help of umbra or of a command. See
// apps/umbra/commands/help.h.

#include "commands/help.h"

#include <algorithm>
#include <print>
#include <span>
#include <string>
#include <string_view>

#include "command_line.h"
#include "commands/command.h"

namespace umbra::commands {

std::string ProgramHelp(const cli::CommandSpec& program,
                        std::span<const cli::CommandSpec> commands) {
  return cli::FormatHelp(program, commands) +
         "\nUMBRA_LOG shows debug or trace messages, of every component "
         "(debug) or one\n(gpu=trace), on stderr or in a file "
         "(gpu=trace:/tmp/gpu.log). -q shows\nerrors only.\n";
}

int Help(const cli::ParsedCommand& help, const cli::CommandSpec& program,
         std::span<const cli::CommandSpec> commands) {
  if (help.arguments().empty()) {
    std::print("{}", ProgramHelp(program, commands));
    return kExitSuccess;
  }
  const std::string_view name = help.arguments().front();
  const auto command =
      std::ranges::find(commands, name, &cli::CommandSpec::name);
  if (command == commands.end()) {
    return UsageError(cli::NotACommand(program, name));
  }
  std::print("{}", cli::FormatCommandHelp(program, *command));
  return kExitSuccess;
}

}  // namespace umbra::commands
