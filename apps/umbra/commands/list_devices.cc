// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra devices` lists the devices. See
// apps/umbra/commands/list_devices.h.

#include "commands/list_devices.h"

#include <print>

#include "commands/command.h"
#include "device_listing.h"
#include "devices.h"

namespace umbra::commands {

int ListDevices() {
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto hardware = devices::ReadHardware();
  if (!hardware.has_value()) {
    return Failure(hardware.error());
  }
  std::print("{}", devices::FormatHardware(*hardware));
  return kExitSuccess;
}

}  // namespace umbra::commands
