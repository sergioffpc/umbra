// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Reads the layer registry through SdfLayer::Find. SdfLayer::Find finds a
// layer without opening it.

#include "layer_registry.h"

#include <pxr/pxr.h>
#include <pxr/usd/sdf/layer.h>

#include <string>

namespace umbra::coordinator::test_support {

bool LayerIsOpen(const std::string& path) {
  return static_cast<bool>(PXR_NS::SdfLayer::Find(path));
}

}  // namespace umbra::coordinator::test_support
