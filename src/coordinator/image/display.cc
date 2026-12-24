// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The destructor of Display, the one member that is not in its header. It gives
// the class's vtable one home, this file.
// include/umbra/coordinator/image/display.h explains the display.

#include "umbra/coordinator/image/display.h"

namespace umbra::coordinator::image {

Display::~Display() = default;

}  // namespace umbra::coordinator::image
