// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The version of umbra, which `umbra version` prints and the release
// process checks against git-cliff's and the branch's.

#pragma once

#include <string_view>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core {

// Returns the version of umbra, "MAJOR.MINOR.PATCH", as declared in the CMake
// project. Cheap; the view is of a string literal.
std::string_view Version();

}  // namespace umbra::core

UMBRA_ASSUME_NONNULL_END
