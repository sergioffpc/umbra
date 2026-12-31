// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The version of umbra, such as 0.6.1: the number that people use to say which
// release they run. `umbra version` prints it. As umbra is released, the
// release process checks it against the name of the release branch, and
// against the version that git-cliff, the tool that writes the changelog,
// computes from the commits.
//
// The version alone does not say which code runs. A Build does
// (include/umbra/base/core/build.h).

#pragma once

#include <string_view>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::core {

// Returns the version of umbra, "MAJOR.MINOR.PATCH", as the CMake project
// declares it. The call is cheap, and the view is of a string literal. This
// is the one place where the version enters umbra. From here on, a Build
// carries it, with the commit.
// NOLINTNEXTLINE(custom-umbra-unit-return): the version enters here, as text.
std::string_view Version();

}  // namespace umbra::base::core

UMBRA_ASSUME_NONNULL_END
