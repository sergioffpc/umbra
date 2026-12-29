// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The live figures of a render node's devices, named for the board that shows
// them. A heartbeat carries each device's figures in the order of the devices
// that the render node reported in kReady, without their names
// (include/umbra/network/protocol/protocol.h). The board of live figures shows
// each under its device's name, with its memory named for its kind
// (include/umbra/base/machine/live_devices.h). This file joins the two.

#pragma once

#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/network/protocol/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// `figures` with the name of `device`, and with its memory named for its kind:
// RAM for a CPU, VRAM for a GPU. The board of live figures holds them so
// (include/umbra/base/machine/live_devices.h).
[[nodiscard]] base::machine::NamedFigures NamedFiguresOf(
    const NodeDevice& device, const base::machine::LiveFigures& figures);

// The same for each device: the first of `figures` goes with the first of
// `devices`, and so on. Whatever is left over in the longer list is dropped.
[[nodiscard]] std::vector<base::machine::NamedFigures> NamedFiguresOf(
    std::span<const NodeDevice> devices,
    std::span<const base::machine::LiveFigures> figures);

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
