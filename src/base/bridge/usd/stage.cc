// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a stage is opened, and how its layers are listed.
//
// OpenStage opens a stage in three steps:
//
// 1. access(2) checks that the file can be read. So a missing or unreadable
//    file fails with the system's reason, which OpenUSD does not give.
// 2. OpenUSD opens the root layer, and composes the stage on it, with every
//    payload or with none, and no session layer. Meanwhile an error mark
//    collects the errors that OpenUSD posts. An exception from OpenUSD fails at
//    once.
// 3. A stage that does not open fails with the collected errors, joined. The
//    mark is then cleared, so that the errors are not also logged.
//
// UsedLayersOf lists the layers in two parts. First come the layers that the
// stage is composed from, in the order OpenUSD gives them. Each layer gives its
// real path when a regular file holds it, and its text otherwise. This part
// leaves out the clips that OpenUSD happens to have opened (see the header).
//
// Then come the clips. UsedLayersOf walks the prims of the stage, and the
// prototypes, the prims that OpenUSD shares among instances. It reads each clip
// set through UsdClipsAPI:
//
// 1. It takes the paths of the clips as OpenUSD resolves them to read values. A
//    clip set may give a template, one path with a frame number to fill in, and
//    ComputeClipAssetPaths gives a path for each number. The manifest follows
//    the clips.
// 2. It lists each clip once, by its resolved path. The stage identity reads
//    the clip from its file, or from its text when it lies inside a package, a
//    file that holds other files. A clip that does not resolve is named as the
//    stage names it, and has no content. So a process that has the file differs
//    from a process that does not.
//
// No clip is opened for this, except a clip inside a package. Otherwise every
// process would parse each clip of a stage of thousands before the run starts.
// When a clip set has no manifest, OpenUSD generates one in memory. That one is
// left out too, since it follows from the clips.

#include "umbra/base/bridge/usd/stage.h"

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

#include "umbra/base/bridge/usd/scene.h"
#include "umbra/base/core/error.h"

namespace umbra::base::bridge::usd {

namespace pxr = PXR_NS;

namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The messages of the errors posted since `mark`, joined by "; ", or
// "unknown error" for none. They are what OpenUSD says when a stage does
// not open.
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

// The error of a stage that does not open, with `code`. Its message is
// "cannot open '<path>': <reason>".
Error CannotOpen(ErrorCode code, std::string_view path,
                 std::string_view reason) {
  return {code, std::format("cannot open '{}': {}", path, reason)};
}

// Whether `path` names a regular file; false for an empty path.
bool IsRegularFile(const std::string& path) {
  std::error_code error;
  return !path.empty() && std::filesystem::is_regular_file(path, error);
}

// The text of the layer at `resolved`, which no file of its own holds, such
// as a layer inside a package. Empty when the layer does not open. UsedLayersOf
// opens no other clip.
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
  // Lists `layer`, which the stage opened, by its identifier. Records its
  // real path too, so that a clip at that path is not listed again.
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
  // `root`, `root` included. Only the prims a render reads count: active,
  // loaded, defined and not abstract.
  void AddClipsUnder(const pxr::UsdPrim& root) {
    for (const pxr::UsdPrim& prim :
         pxr::UsdPrimRange(root, pxr::UsdPrimDefaultPredicate)) {
      AddClipsOf(pxr::UsdClipsAPI(prim));
    }
  }

  // The layers listed, in the order they were added.
  [[nodiscard]] std::vector<UsedLayer> Take() && { return std::move(layers_); }

 private:
  // Lists the clips and manifest of each clip set of `clips`. The sets come
  // in the order of their names, which a VtDictionary keeps. So the
  // coordinator node and the render node list them alike.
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
  // listed already. A clip that does not resolve is named as authored and
  // has no content. A process that has the file names it by its resolved
  // path, and so differs.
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

  // The layers listed, in the order they were added.
  std::vector<UsedLayer> layers_;
  // The identifiers and real paths of the layers listed. A clip's resolved
  // path is checked against both. So a clip that is also a composed layer
  // is listed once.
  std::unordered_set<std::string> listed_;
};

}  // namespace

std::expected<pxr::UsdStageRefPtr, Error> OpenStage(const std::string& path,
                                                    Payloads payloads) {
  // OpenUSD gives no reason for a file it cannot read. The system does.
  if (access(path.c_str(), R_OK) != 0) {
    const int reason = errno;
    return std::unexpected(CannotOpen(
        reason == ENOENT ? ErrorCode::kNotFound : ErrorCode::kInvalidArgument,
        path, std::generic_category().message(reason)));
  }
  const pxr::TfErrorMark mark;
  pxr::UsdStageRefPtr stage;
  try {
    // The layer stays open while `root` holds it. The stage takes its handle
    // from the layer registry.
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
  // Leaves out the clip layers the stage happens to have opened. The walk
  // below lists every clip, opened or not.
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

}  // namespace umbra::base::bridge::usd
