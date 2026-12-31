// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Looks a layer up in OpenUSD's layer registry, with SdfLayer::Find.
// SdfLayer::Find returns a layer that is already open, and opens none. So the
// question does not change the answer. layer_registry.h says what the tests use
// it for.

#include "layer_registry.h"

#include <pxr/pxr.h>
#include <pxr/usd/sdf/layer.h>

#include <string>

namespace umbra::coordinator::run::test_support {

bool LayerIsOpen(const std::string& path) {
  return static_cast<bool>(PXR_NS::SdfLayer::Find(path));
}

}  // namespace umbra::coordinator::run::test_support
