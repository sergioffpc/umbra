// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tells the coordinator node's tests whether OpenUSD's layer registry holds a
// layer. The tests cannot include OpenUSD's headers. They are built without
// RTTI, as every module but the bridge is
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// A layer stays in the registry while any stage or handle holds it. So when
// a stage's layer is not in the registry, no stage of this process holds
// that layer open.

#pragma once

#include <string>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run::test_support {

// Returns whether a stage or handle of this process holds the layer at
// `path` open, as SdfLayer::Find reports it.
[[nodiscard]] bool LayerIsOpen(const std::string& path);

}  // namespace umbra::coordinator::run::test_support

UMBRA_ASSUME_NONNULL_END
