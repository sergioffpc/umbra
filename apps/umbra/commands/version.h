// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra version [--build-options]`, or `umbra --version`, prints umbra's
// version on stdout. With --build-options, it also prints how umbra is built:
// the target CPU, the commit, the build type and the compiler
// (include/umbra/base/core/build_info.h). All the machines of a cluster run one
// build, and this shows which one a machine has. The command touches neither
// the hardware nor the libraries.

#pragma once

#include <array>

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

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

// Prints the version, and how umbra is built when `version` has
// --build-options. `version` is the command line of `umbra version`, or
// the global options that hold --version.
void PrintVersion(const cli::ParsedCommand& version);

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
