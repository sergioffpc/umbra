// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bash completion script of a program. It is generated from the tables
// of the program's command line (command_line.h). The parser and the help
// read the same tables. So a new command or option completes without a
// second edit.
//
// bash calls the script's function, _<program>, with two variables.
// COMP_WORDS holds the words of the command line, and COMP_CWORD the index
// of the word being completed. bash offers the words that the function
// leaves in COMPREPLY. The function reads the words before the completed
// one as the parser does. First come the global options, then the command,
// then the command's options and arguments. A "--" ends the options. The
// function completes the word as:
// - the global options, or the commands, before a command;
// - the command's options, long and short, for a word that starts with '-';
// - an option's value, after an option that takes one ("--root dir" or
//   "--root=dir", which bash splits at '=' into three words). The value
//   completes to the option's choices when it has any, and to directories
//   when its placeholder is <dir>. Otherwise it completes to nothing, since
//   the value is no file;
// - the command's argument otherwise. The argument completes to the
//   command's argument choices when it has any, and to the commands for a
//   <command>. For a <scene>, it completes to scenes: the .usd, .usda, .usdc
//   and .usdz files, and the directories that may hold them.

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
