// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bash completion script of a program, generated from the tables of its
// command line (command_line.h), the same tables its parser and help read,
// so that a new command or option completes without a second edit.
//
// bash calls the script's function, _<program>, with the words of the
// command line in COMP_WORDS and the index of the word being completed in
// COMP_CWORD, and offers the words it leaves in COMPREPLY. The function
// reads the words before it as the parser does (global options, the
// command, then the command's options and arguments, "--" ending the
// options) and completes the word as:
//
//   - the global options, or the commands, before a command;
//   - the command's options, long and short, for a word starting with '-';
//   - an option's value after an option that takes one ("--root dir",
//     "--root=dir", which bash splits at '=' into three words): its choices
//     when it has any, directories when its placeholder is <dir>, and
//     nothing otherwise, its value being no file;
//   - the command's argument otherwise: its argument choices when it has
//     any, the commands for a <command>, and scenes, the .usd, .usda, .usdc
//     and .usdz files and the directories that may hold them, for a
//     <scene>.

#ifndef UMBRA_APPS_UMBRA_BASH_COMPLETION_H_
#define UMBRA_APPS_UMBRA_BASH_COMPLETION_H_

#include <span>
#include <string>

#include "command_line.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cli {

// The bash script that completes `program`, whose commands are `commands`:
// the function _<program> and the `complete` that binds it to the program's
// name, which bash also matches for a path to it (build/debug/bin/umbra).
[[nodiscard]] std::string FormatBashCompletion(
    const CommandSpec& program, std::span<const CommandSpec> commands);

}  // namespace umbra::cli

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_BASH_COMPLETION_H_
