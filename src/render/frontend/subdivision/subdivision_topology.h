// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file describes a cage to OpenSubdiv. The description is the cage's
// topology: how its faces, edges and points join, and not where the points are.
// It also names the edges and points that are sharp, the faces that are holes,
// and the channels of the face-varying values. These are explained in
// include/umbra/render/frontend/subdivision/subdivision.h.

#pragma once

#include <opensubdiv/far/topologyRefiner.h>

#include <expected>
#include <memory>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::subdivision {

// The topology of `surface`, which OpenSubdiv evaluates the limit surface
// from. It holds only the base level: the cage itself, with no step of
// subdivision taken. Fails for a Loop cage
// with a face that is not a triangle, and for a cage whose indices do not
// fit in an int. Fails too when Far rejects the topology.
[[nodiscard]] std::expected<std::unique_ptr<::OpenSubdiv::Far::TopologyRefiner>,
                            std::string>
CreateRefiner(const Surface& surface);

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
