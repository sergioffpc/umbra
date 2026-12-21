// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A device's render of a frame, as the frame's report holds it
// (apps/umbra/diagnostics.md). A render node sends each device's figures
// of each product (include/umbra/network/protocol/render_node_figures.h).
// The report writes them for each product, and sums the samples dropped and
// the rays over the products. frame_report.cc writes the rest of the
// device's entry: its name, kind, fit, commit, waits and slowdowns.

#pragma once

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/network/protocol/render_node_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// A device's render of a product: its passes, its batches and their mean
// time, its time, the part of that time spent waiting for work, and the
// rays it traced, by kind.
[[nodiscard]] base::bridge::json::Value DeviceProductOf(
    const network::protocol::DeviceProductFigures& product);

// The samples `device` dropped over the frame, summed over its products.
[[nodiscard]] base::quantity::SampleTotal DroppedBy(
    const network::protocol::DeviceFigures& device);

// The rays `device` traced over the frame, by kind, summed over its
// products. Null for a device that rendered no product, as one that sat the
// frame out.
[[nodiscard]] base::bridge::json::Value DeviceRaysOf(
    const network::protocol::DeviceFigures& device);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
