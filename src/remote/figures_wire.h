// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's figures of a frame are laid out in a payload, for
// the two messages that carry them (include/umbra/remote/protocol.h): see
// src/remote/figures_wire.cc for the layout.

#pragma once

#include "umbra/core/safety.h"
#include "umbra/remote/render_node_figures.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote::internal {

// Writes `figures` into `out`, struct by struct, member by member.
void PutFigures(WireWriter& out, const RenderNodeFigures& figures);

// The figures `wire` holds next, as PutFigures wrote them; `wire` has
// failed when they do not read.
[[nodiscard]] RenderNodeFigures GetFigures(WireReader& wire);

}  // namespace umbra::remote::internal

UMBRA_ASSUME_NONNULL_END
