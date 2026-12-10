// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an asset path is read as the file it names: see src/delegate/asset.h.

#include "asset.h"

#include <pxr/usd/ar/packageUtils.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>

#include <expected>
#include <format>
#include <optional>
#include <string>

#include "umbra/core/error.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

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

}  // namespace umbra::delegate::internal
