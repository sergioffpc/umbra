// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's figures of a frame are laid out in a payload. Two
// messages carry the figures, kFigures and kLeave
// (include/umbra/network/protocol/protocol.h).
// src/network/protocol/figures_wire.cc gives the layout.

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol::internal {

// Writes `figures` into `out`, struct by struct, member by member.
void PutFigures(WireWriter& out, const RenderNodeFigures& figures);

// The figures `wire` holds next, as PutFigures wrote them. When the figures
// do not read, `wire` has failed.
[[nodiscard]] RenderNodeFigures GetFigures(WireReader& wire);

}  // namespace umbra::network::protocol::internal

UMBRA_ASSUME_NONNULL_END
