// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The parse of an IES profile's photometry from the text of its file: the
// candela table a light holds and its power, without the TILT data, which
// src/delegate/ies_tilt.h parses from the same text. It opens no file and
// holds no OpenUSD type; src/delegate/ies_profile.h, which reads the file,
// explains what a profile is.

#pragma once

#include <expected>
#include <string>

#include "host_copy.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The photometry of the profile `text`, the whole text of an IES file: in
// type C, its symmetries unfolded, unnormalized, with no TILT data. Fails
// with why when `text` is not a valid profile; it throws nothing.
[[nodiscard]] std::expected<host::IesProfile, std::string> ParseIesPhotometry(
    const std::string& text);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
