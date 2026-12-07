// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The display's one out-of-line member, so that its vtable has one home;
// the interface is in include/umbra/render/display.h.

#include "umbra/render/display.h"

namespace umbra::render {

Display::~Display() = default;

}  // namespace umbra::render
