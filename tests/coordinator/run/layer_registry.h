// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tells the coordinator node's tests whether OpenUSD holds a file of the scene
// open.
//
// A stage is a scene as OpenUSD holds it in memory. OpenUSD composes it from
// layers, one for each file. OpenUSD keeps every open layer in a registry, and
// a layer stays there while any stage or handle holds it. So when a layer is
// not in the registry, no stage of this process holds it. That is how a test
// sees that the coordinator node has closed its stage.
//
// The tests cannot ask OpenUSD themselves. OpenUSD's headers need exceptions
// and RTTI, and the tests are built without them, as most of umbra is
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). This header
// names nothing of OpenUSD, so the tests can include it.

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
