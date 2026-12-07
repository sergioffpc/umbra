// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra version [--build-options]`, or `umbra --version`: umbra's version
// on stdout, and with --build-options how it was built: the CPU it was
// built for, the commit, the build type and the compiler
// (include/umbra/core/build_info.h). It touches neither the hardware nor
// the libraries.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_VERSION_H_
#define UMBRA_APPS_UMBRA_COMMANDS_VERSION_H_

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// The options of `umbra version`.
inline constexpr std::array<cli::OptionSpec, 2> kVersionOptions = {
    cli::FlagOption('\0', "build-options", "also show build options"),
    kHelpOption,
};

// `umbra version`, as the parser and the help see it.
inline constexpr cli::CommandSpec kVersionCommand = {
    .name = "version",
    .summary = "Display version information",
    .options = kVersionOptions,
    .arguments = {},
    .argument_choices = {},
};

// Shows the version, and with `version`'s --build-options how umbra was
// built; `version` is the command, or the global options of --version.
void PrintVersion(const cli::ParsedCommand& version);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_VERSION_H_
