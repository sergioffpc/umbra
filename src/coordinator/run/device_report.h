// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What one device did in a frame, as the report of the frame holds it. It is a
// part of the object for programs that
// include/umbra/coordinator/run/frame_report.h describes, and
// apps/umbra/diagnostics.md lists its members.
//
// A render node sends the figures of each device for each product
// (include/umbra/network/protocol/render_node_figures.h). This file writes them
// per product. It also adds up over the products the samples dropped and the
// rays traced. frame_report.cc writes the rest of the entry of a device: its
// name, kind, fit, commit, waits and slowdowns.

#pragma once

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/network/protocol/render_node_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// What a device did of one product: its passes; the batches it took them in,
// with their mean time; its time, and the part of it that the device waited for
// passes; and its rays, by kind. The kinds are in
// include/umbra/contract/pass/ray_counts.h.
[[nodiscard]] base::bridge::json::Value DeviceProductOf(
    const network::protocol::DeviceProductFigures& product);

// The samples `device` dropped over the frame, summed over its products.
[[nodiscard]] base::quantity::SampleTotal DroppedBy(
    const network::protocol::DeviceFigures& device);

// The rays that `device` traced over the frame, by kind, added up over its
// products. Null for a device that rendered no product, such as one without
// room for the frame.
[[nodiscard]] base::bridge::json::Value DeviceRaysOf(
    const network::protocol::DeviceFigures& device);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
