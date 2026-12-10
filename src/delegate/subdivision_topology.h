// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The topology of a cage, for OpenSubdiv to evaluate: its faces, holes,
// creases, corners and face-varying channels, described to the Far layer.

#pragma once

#include <opensubdiv/far/topologyRefiner.h>

#include <expected>
#include <memory>
#include <string>

#include "subdivision.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal::subdivision {

// The topology of `surface`, for OpenSubdiv to refine: its base level, the
// cage itself, refined no further. Fails for a Loop cage with a face that
// is not a triangle, for a cage whose indices do not fit in an int, and
// when Far rejects the topology.
[[nodiscard]] std::expected<std::unique_ptr<::OpenSubdiv::Far::TopologyRefiner>,
                            std::string>
CreateRefiner(const Surface& surface);

}  // namespace umbra::delegate::internal::subdivision

UMBRA_ASSUME_NONNULL_END
