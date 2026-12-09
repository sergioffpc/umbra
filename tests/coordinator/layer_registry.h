// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What OpenUSD's layer registry holds, for the coordinator's tests, which
// cannot include OpenUSD's headers: they are built without RTTI, as every
// module but the bridge is
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
// A layer stays in the registry while any stage or handle holds it, so a
// layer of a stage that is not in it shows that no stage of this process
// holds it open.

#pragma once

#include <string>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::test_support {

// Whether some stage or handle of this process holds the layer at `path`
// open (SdfLayer::Find).
[[nodiscard]] bool LayerIsOpen(const std::string& path);

}  // namespace umbra::coordinator::test_support

UMBRA_ASSUME_NONNULL_END
