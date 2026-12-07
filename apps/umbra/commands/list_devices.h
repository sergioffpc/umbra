// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// `umbra devices`: the devices umbra can render on, and the hardware
// behind them, on stdout (apps/umbra/device_listing.h), once the libraries
// are initialized. The file is not named after its command, as the other
// commands' are: a commands/devices.h would hide apps/umbra/devices.h from
// the files beside it that include that.

#ifndef UMBRA_APPS_UMBRA_COMMANDS_LIST_DEVICES_H_
#define UMBRA_APPS_UMBRA_COMMANDS_LIST_DEVICES_H_

#include "command_line.h"
#include "commands/command.h"
#include "umbra/core/safety.h"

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

// Runs `umbra devices`; gives umbra's exit status.
int ListDevices();

}  // namespace umbra::commands

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_COMMANDS_LIST_DEVICES_H_
