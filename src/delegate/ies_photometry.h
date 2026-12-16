// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Parses an IES profile's photometry from the text of its file. The result
// is the candela table a light holds, and its power. The TILT data is left
// out: src/delegate/ies_tilt.h parses it from the same text. This file opens
// no file and holds no OpenUSD type. src/delegate/ies_profile.h reads the
// file and explains what a profile is.

#pragma once

#include <expected>
#include <string>

#include "host_copy.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// Parses the photometry of `text`, the whole text of an IES file. The
// photometry is in type C, its symmetries unfolded, and unnormalized, with
// no TILT data. Fails with the reason when `text` is not a valid profile.
// Throws nothing.
[[nodiscard]] std::expected<host::IesProfile, std::string> ParseIesPhotometry(
    const std::string& text);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
