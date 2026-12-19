// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// This file describes the topology of a cage to OpenSubdiv's Far layer, for
// OpenSubdiv to evaluate. The topology is the cage's faces, holes, creases,
// corners and face-varying channels.

#pragma once

#include <opensubdiv/far/topologyRefiner.h>

#include <expected>
#include <memory>
#include <string>

#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/subdivision/subdivision.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::subdivision {

// The topology of `surface`, for OpenSubdiv to refine. It holds only the
// base level, the cage itself, refined no further. Fails for a Loop cage
// with a face that is not a triangle, and for a cage whose indices do not
// fit in an int. Fails too when Far rejects the topology.
[[nodiscard]] std::expected<std::unique_ptr<::OpenSubdiv::Far::TopologyRefiner>,
                            std::string>
CreateRefiner(const Surface& surface);

}  // namespace umbra::render::frontend::subdivision

UMBRA_ASSUME_NONNULL_END
