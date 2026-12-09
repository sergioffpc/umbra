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
// otherwise, without the clip layers OpenUSD happened to open (see the
// header). The clips are listed instead by walking the composed prims, and
// the instance prototypes, and reading each clip set through UsdClipsAPI:
//
// 1. its clip asset paths as OpenUSD resolves them for value resolution,
//    template clips expanded (ComputeClipAssetPaths), then its manifest;
// 2. each one once, by its resolved path, from its file, or from its text
//    when it lies inside a package; one that does not resolve is named as
//    authored and read as nothing, so that a process that has the file
//    differs from one that does not.
//
// No clip is opened for this, except one inside a package: a stage of
// thousands of clips would otherwise parse each one, in every process,
// before the run starts. A manifest OpenUSD generates in memory, when none
// is authored, is left out too: it is derived from the clips.

#include "umbra/ext/usd/stage.h"

#include <pxr/base/tf/error.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/declareHandles.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/clipsAPI.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primFlags.h>
#include <pxr/usd/usd/primRange.h>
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
#include <unordered_set>
#include <utility>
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

// Whether `path` names a regular file; false for an empty path.
bool IsRegularFile(const std::string& path) {
  std::error_code error;
  return !path.empty() && std::filesystem::is_regular_file(path, error);
}

// The text of the layer at `resolved`, which no file of its own holds, as
// a layer inside a package; empty when it does not open. The one clip
// UsedLayersOf opens.
std::string TextOfPackagedLayer(const std::string& resolved) {
  std::string text;
  if (const pxr::SdfLayerRefPtr layer = pxr::SdfLayer::FindOrOpen(resolved)) {
    layer->ExportToString(&text);
  }
  return text;
}

// The layers UsedLayersOf lists, each once.
class LayerList {
 public:
  // Lists `layer`, which the stage opened.
  void AddLayer(const pxr::SdfLayerHandle& layer) {
    UsedLayer& used = layers_.emplace_back();
    used.identifier = layer->GetIdentifier();
    listed_.insert(used.identifier);
    const std::string path =
        layer->IsAnonymous() ? std::string() : layer->GetRealPath();
    if (IsRegularFile(path)) {
      listed_.insert(path);
      used.file = path;
    } else {
      layer->ExportToString(&used.text);
    }
  }

  // Lists the clips and manifests of every clip set of the prims under
  // `root`, `root` included, that a render reads: active, loaded, defined
  // and not abstract.
  void AddClipsUnder(const pxr::UsdPrim& root) {
    for (const pxr::UsdPrim& prim :
         pxr::UsdPrimRange(root, pxr::UsdPrimDefaultPredicate)) {
      AddClipsOf(pxr::UsdClipsAPI(prim));
    }
  }

  // The layers listed, in the order they were.
  [[nodiscard]] std::vector<UsedLayer> Take() && { return std::move(layers_); }

 private:
  // Lists the clips and manifest of each of `clips`' sets, in the order of
  // their names, which a VtDictionary keeps, so that both sides list alike.
  void AddClipsOf(const pxr::UsdClipsAPI& clips) {
    pxr::VtDictionary sets;
    if (!clips.GetClips(&sets)) {
      return;
    }
    for (const auto& entry : sets) {
      for (const pxr::SdfAssetPath& asset :
           clips.ComputeClipAssetPaths(entry.first)) {
        AddClip(asset);
      }
      pxr::SdfAssetPath manifest;
      if (clips.GetClipManifestAssetPath(&manifest, entry.first)) {
        AddClip(manifest);
      }
    }
  }

  // Lists the clip or manifest `asset` by its resolved path, unless it is
  // listed already. One that does not resolve is named as authored and read
  // as nothing: a process that has the file names it otherwise, and
  // differs.
  void AddClip(const pxr::SdfAssetPath& asset) {
    const std::string& resolved = asset.GetResolvedPath();
    const std::string& identifier =
        resolved.empty() ? asset.GetAssetPath() : resolved;
    if (identifier.empty() || !listed_.insert(identifier).second) {
      return;
    }
    UsedLayer& used = layers_.emplace_back();
    used.identifier = identifier;
    if (IsRegularFile(resolved)) {
      used.file = resolved;
    } else if (!resolved.empty()) {
      used.text = TextOfPackagedLayer(resolved);
    }
  }

  std::vector<UsedLayer> layers_;
  // The identifiers and real paths of the layers listed: a clip's resolved
  // path is checked against both, so that a clip that is also a composed
  // layer is listed once.
  std::unordered_set<std::string> listed_;
};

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
  LayerList list;
  // Without the clip layers the stage happened to open: the walk below
  // lists them all, whether opened or not.
  for (const pxr::SdfLayerHandle& layer :
       stage.GetUsedLayers(/*includeClipLayers=*/false)) {
    list.AddLayer(layer);
  }
  list.AddClipsUnder(stage.GetPseudoRoot());
  for (const pxr::UsdPrim& prototype : stage.GetPrototypes()) {
    list.AddClipsUnder(prototype);
  }
  return std::move(list).Take();
}

}  // namespace umbra::ext::usd
