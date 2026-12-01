// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the command-line parser (apps/umbra/command_line.h) on the
// arguments of a command with choices, `umbra completion <shell>`: the
// parser accepts a shell of the command's table and refuses any other as a
// usage error naming what it expects, and the command's help lists the
// choices.

#include "command_line.h"

#include <gtest/gtest.h>

#include <array>
#include <string>
#include <string_view>

#include "program.h"
#include "umbra/core/error.h"

namespace umbra::umbra {
namespace {

using commands::kCommands;
using commands::kCompletionCommand;
using commands::kProgram;

TEST(CommandLineTest, AcceptsAnArgumentAmongTheChoices) {
  constexpr std::array<const char*, 2> kArgs = {"completion", "bash"};
  const auto parsed = cli::Parse(kProgram, kCommands, kArgs);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message();
  ASSERT_TRUE(parsed->command.has_value());
  EXPECT_EQ(parsed->command->name(), "completion");
  ASSERT_EQ(parsed->command->arguments().size(), 1U);
  EXPECT_EQ(parsed->command->arguments().front(), "bash");
}

TEST(CommandLineTest, RefusesAnArgumentOutsideTheChoices) {
  constexpr std::array<const char*, 2> kArgs = {"completion", "zsh"};
  const auto parsed = cli::Parse(kProgram, kCommands, kArgs);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code(), core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(parsed.error().message(),
            "completion: <shell> expects bash, got 'zsh'");
}

TEST(CommandLineTest, ListsTheChoicesOfTheArgumentsInTheHelp) {
  EXPECT_EQ(cli::FormatCommandHelp(kProgram, kCompletionCommand),
            "usage: umbra completion <shell>\n"
            "\n"
            "    <shell>                 bash\n");
}

}  // namespace
}  // namespace umbra::umbra
