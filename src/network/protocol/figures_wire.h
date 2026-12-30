// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes and reads a render node's figures of a frame
// (include/umbra/network/protocol/render_node_figures.h) as bytes of a payload.
// They are apart from the messages because two kinds of message carry them:
// kFigures at the end of a frame, and kBye when the render node leaves
// (include/umbra/network/protocol/protocol.h).

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol::internal {

// Writes `figures` into `out`, struct by struct, member by member.
void PutFigures(WireWriter& out, const RenderNodeFigures& figures);

// The figures `wire` holds next, as PutFigures wrote them. When the figures
// do not read, `wire` has failed.
[[nodiscard]] RenderNodeFigures GetFigures(WireReader& wire);

// Writes the bytes of each MemoryKind of `held` into `out`, in the kinds'
// order. Their number is fixed, so no count goes before them. A device's
// commit carries them, in the figures and in kCommitted.
void PutKinds(WireWriter& out, const contract::metric::HeldByKind& held);

// The bytes by kind PutKinds wrote.
[[nodiscard]] contract::metric::HeldByKind GetKinds(WireReader& wire);

}  // namespace umbra::network::protocol::internal

UMBRA_ASSUME_NONNULL_END
