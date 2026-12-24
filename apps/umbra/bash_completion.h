// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The script with which bash completes umbra's command line.
//
// The problem. A user types "umbra render --fr" and presses Tab. bash can fill
// in the rest, "--frames", only if something tells it which options umbra has.
// That is the task of a completion script, which bash loads. A script written
// by hand would have to change with each new option.
//
// The solution. FormatBashCompletion writes the script from the tables of the
// command line (command_line.h), which the parser and the help also read. So a
// new command or option completes without a second edit.
//
// How bash asks. For each Tab, bash calls a function of the script, _<program>.
// It passes the command line in two variables: COMP_WORDS holds the words, and
// COMP_CWORD the index of the word to complete. The function puts the possible
// words in the variable COMPREPLY, and bash offers them.
//
// What the function offers. It reads the words before the one to complete as
// the parser does: first the global options, then the command, then the
// command's options and arguments, where "--" ends the options. Then it offers:
//
// - before a command, the commands, or the global options for a word that
//   starts with '-';
// - after a command, the command's options, long and short, for a word that
//   starts with '-';
// - after an option that takes a value, the option's choices, when it has any.
//   For a value that the help calls <dir>, it offers directories. For any other
//   value it offers nothing, since the value is no file. The value may come as
//   "--root dir" or "--root=dir", which bash splits at '=' into three words;
// - otherwise, the command's argument: its argument choices, when it has any;
//   the commands, for a <command>; or scenes, for a <scene>. Those are the
//   .usd, .usda, .usdc and .usdz files, and the directories that may hold them.

#pragma once

#include <span>
#include <string>

#include "command_line.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cli {

// The bash script that completes `program`, whose commands are `commands`.
// The script holds the function _<program>, and the `complete` that binds
// it to the program's name. bash also matches that name for a path to the
// program (build/debug/bin/umbra).
[[nodiscard]] std::string FormatBashCompletion(
    const CommandSpec& program, std::span<const CommandSpec> commands);

}  // namespace umbra::cli

UMBRA_ASSUME_NONNULL_END
