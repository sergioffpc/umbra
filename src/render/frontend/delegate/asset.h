// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the file that an asset path names is read. USD calls a file that a scene
// refers to, such as a texture, an asset. Hydra hands its path over already
// resolved: turned into the place where the file really is.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>

#include <expected>
#include <optional>
#include <string>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The absolute file that `asset` resolves to through Ar, or none when it
// does not resolve. Fails with kInvalidArgument, naming `owner`, when the
// asset is inside a package (.usdz), which is not a file.
[[nodiscard]] std::expected<std::optional<std::string>, base::core::Error>
ResolveAsset(const pxr::SdfAssetPath& asset, const pxr::SdfPath& owner);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
