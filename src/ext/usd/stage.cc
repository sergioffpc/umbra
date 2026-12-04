// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a stage is opened.
//
// 1. access(2) checks that the file can be read, so that a missing or
//    unreadable file fails with the system's reason, which OpenUSD would
//    not give.
// 2. An error mark collects what OpenUSD posts while the root layer is
//    found or opened and the stage composed on it, with every payload
//    loaded or none and no session layer; an exception from OpenUSD fails
//    at once.
// 3. A stage that did not open fails with the errors the mark collected,
//    joined; the mark is cleared, so that they are not also logged.
//
// The layers a stage used are read in the order OpenUSD gives them, each
// one's real path when a regular file holds it, its exported text
// otherwise.

#include "umbra/ext/usd/stage.h"

#include <pxr/base/tf/error.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/stage.h>
#include <unistd.h>

#include <cerrno>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/ext/usd/scene.h"

namespace umbra::ext::usd {

namespace pxr = PXR_NS;

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The messages of the errors posted since `mark`, joined: what OpenUSD
// says when a stage does not open.
std::string ErrorMessages(const pxr::TfErrorMark& mark) {
  std::string joined;
  for (const pxr::TfError& error : mark) {
    if (!joined.empty()) {
      joined += "; ";
    }
    joined += error.GetCommentary();
  }
  return joined.empty() ? std::string("unknown error") : joined;
}

// The error of a stage that does not open, with `code`: "cannot open
// '<path>': <reason>".
Error CannotOpen(ErrorCode code, std::string_view path,
                 std::string_view reason) {
  return {code, std::format("cannot open '{}': {}", path, reason)};
}

}  // namespace

std::expected<pxr::UsdStageRefPtr, Error> OpenStage(const std::string& path,
                                                    Payloads payloads) {
  // OpenUSD gives no reason for a file it cannot read; the system does.
  if (access(path.c_str(), R_OK) != 0) {
    const int reason = errno;
    return std::unexpected(CannotOpen(
        reason == ENOENT ? ErrorCode::kNotFound : ErrorCode::kInvalidArgument,
        path, std::generic_category().message(reason)));
  }
  const pxr::TfErrorMark mark;
  pxr::UsdStageRefPtr stage;
  try {
    // The layer stays open while `root` holds it; its handle comes from the
    // layer registry, as the stage takes it.
    if (const auto root = pxr::SdfLayer::FindOrOpen(path)) {
      stage = pxr::UsdStage::Open(
          pxr::SdfLayer::Find(path), pxr::SdfLayerHandle(),
          payloads == Payloads::kLoaded ? pxr::UsdStage::LoadAll
                                        : pxr::UsdStage::LoadNone);
    }
  } catch (const std::exception& error) {
    mark.Clear();
    return std::unexpected(
        CannotOpen(ErrorCode::kInvalidArgument, path, error.what()));
  }
  if (!stage) {
    const std::string reason = ErrorMessages(mark);
    mark.Clear();
    return std::unexpected(
        CannotOpen(ErrorCode::kInvalidArgument, path, reason));
  }
  return stage;
}

std::vector<UsedLayer> UsedLayersOf(const pxr::UsdStage& stage) {
  std::vector<UsedLayer> layers;
  for (const pxr::SdfLayerHandle& layer : stage.GetUsedLayers()) {
    UsedLayer& used = layers.emplace_back();
    used.identifier = layer->GetIdentifier();
    const std::string path =
        layer->IsAnonymous() ? std::string() : layer->GetRealPath();
    std::error_code error;
    if (!path.empty() && std::filesystem::is_regular_file(path, error)) {
      used.file = path;
    } else {
      layer->ExportToString(&used.text);
    }
  }
  return layers;
}

}  // namespace umbra::ext::usd
