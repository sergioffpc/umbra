// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The version of umbra. `umbra version` prints it. The release process
// checks it against the release branch's name and git-cliff's bumped
// version.

#pragma once

#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// Returns the version of umbra, "MAJOR.MINOR.PATCH", as the CMake project
// declares it. The call is cheap, and the view is of a string literal. The
// version enters umbra here. A Build carries it with the commit
// (include/umbra/base/core/build.h).
// NOLINTNEXTLINE(umbra-unit-return): the version enters umbra here, as text.
std::string_view Version();

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
