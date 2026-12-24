// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra devices` prints on stdout the devices that umbra can render on, and
// the hardware behind them (apps/umbra/device_listing.h). A user finds there
// the names that --devices takes. The command first initializes the libraries.
//
// The name of this file. The files of the other commands have the name of their
// command. A file commands/devices.h would hide apps/umbra/devices.h from the
// files beside it that include apps/umbra/devices.h.

#pragma once

#include "command_line.h"
#include "commands/command.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::commands {

// `umbra devices`, as the parser and the help see it.
inline constexpr cli::CommandSpec kDevicesCommand = {
    .name = "devices",
    .summary = "List the devices umbra can render on",
    .options = kHelpOnly,
    .arguments = {},
    .argument_choices = {},
};

// Runs `umbra devices`, and returns umbra's exit status.
int ListDevices();

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END
