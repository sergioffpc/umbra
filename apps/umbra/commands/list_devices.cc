// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra devices` lists the devices. See
// apps/umbra/commands/list_devices.h.

#include "commands/list_devices.h"

#include <print>

#include "command_line.h"
#include "commands/command.h"
#include "device_listing.h"
#include "devices.h"
#include "umbra/base/bridge/json/json.h"

namespace umbra::commands {

int ListDevices(const cli::ParsedCommand& devices) {
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto hardware = umbra::devices::ReadHardware();
  if (!hardware.has_value()) {
    return Failure(hardware.error());
  }
  if (devices.Count("json") == 0) {
    std::print("{}", umbra::devices::FormatHardware(*hardware));
    return kExitSuccess;
  }
  const auto line =
      base::bridge::json::Serialize(umbra::devices::HardwareObject(*hardware));
  if (!line.has_value()) {
    return Failure(line.error());
  }
  std::print("{}\n", *line);
  return kExitSuccess;
}

}  // namespace umbra::commands
