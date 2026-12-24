// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Finds the file on disk that an asset path names.
// src/render/frontend/delegate/asset.h says what an asset is.

#include "asset.h"

#include <pxr/usd/ar/packageUtils.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>

#include <expected>
#include <format>
#include <optional>
#include <string>

#include "umbra/base/core/error.h"

namespace umbra::render::frontend::delegate {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

}  // namespace

std::expected<std::optional<std::string>, Error> ResolveAsset(
    const pxr::SdfAssetPath& asset, const pxr::SdfPath& owner) {
  // Hydra hands assets over already resolved by Ar.
  const std::string& resolved = asset.GetResolvedPath();
  if (resolved.empty()) {
    return std::nullopt;
  }
  if (pxr::ArIsPackageRelativePath(resolved)) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("{}: {} is inside the package {}, and umbra reads only "
                    "files on disk",
                    owner.GetString(), asset.GetAssetPath(),
                    pxr::ArSplitPackageRelativePathOuter(resolved).first)));
  }
  return resolved;
}

}  // namespace umbra::render::frontend::delegate
