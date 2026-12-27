// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a material prim syncs.
// include/umbra/render/frontend/delegate/material_prim.h says what it is.

#include "umbra/render/frontend/delegate/material_prim.h"

#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <expected>

#include "scene_index.h"
#include "umbra/base/core/proto.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/render/frontend/delegate/material.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

// Returns the translation of a material prim before it syncs, and after its
// host copy is committed. It holds no network.
TranslatedMaterial NotSynced() {
  return {
      .network = std::unexpected("not synced"),
      .unresolved = {},
      .unsupported_terminals = {},
  };
}

}  // namespace

MaterialPrim::MaterialPrim(const pxr::SdfPath& prim_id,
                           SyncCounter* UMBRA_NULLABLE counter)
    : pxr::HdMaterial(prim_id), counter_(counter), translation_(NotSynced()) {}

void MaterialPrim::FreeHostCopy() {
  translation_ = NotSynced();
  changed_ = Changed::kNo;
}

pxr::HdDirtyBits MaterialPrim::GetInitialDirtyBitsMask() const {
  return pxr::HdMaterial::AllDirty;
}

void MaterialPrim::Sync(pxr::HdSceneDelegate* scene_delegate,
                        pxr::HdRenderParam* UMBRA_NULLABLE /*render_param*/,
                        pxr::HdDirtyBits* dirty_bits) {
  const SyncTimer timer(counter_, contract::metric::PrimType::kMaterial);
  *dirty_bits = pxr::HdMaterial::Clean;
  // A fallback prim translates nothing.
  if (counter_ == nullptr) {
    return;
  }
  const pxr::HdContainerDataSourceHandle prim =
      PrimDataSource(*scene_delegate, GetId());
  if (umbra::proto::Enabled()) {
    const pxr::HdMaterialNetworkSchema ri =
        pxr::HdMaterialSchema::GetFromParent(prim).GetMaterialNetwork(
            pxr::TfTokenVector{pxr::TfToken("ri")});
    if (ri.IsDefined()) {
      const pxr::HdDataSourceMaterialNetworkInterface shaders(
          GetId(), ri.GetContainer(), prim);
      for (const pxr::TfToken& node : shaders.GetNodeNames()) {
        if (!node.GetString().ends_with("PxrPtexture_surface")) {
          continue;
        }
        const pxr::VtValue file =
            shaders.GetNodeParameterValue(node, pxr::TfToken("filename"));
        if (file.IsHolding<pxr::SdfAssetPath>()) {
          umbra::proto::Textures& textures = umbra::proto::TheTextures();
          const std::scoped_lock lock(textures.mutex);
          textures.file_of_material[GetId().GetString()] =
              file.UncheckedGet<pxr::SdfAssetPath>().GetResolvedPath();
        }
      }
    }
  }
  // Takes the network of the first render context of MaterialRenderContexts
  // that the material authors.
  const pxr::HdMaterialNetworkSchema schema =
      pxr::HdMaterialSchema::GetFromParent(prim).GetMaterialNetwork(
          MaterialRenderContexts());
  if (schema.IsDefined()) {
    const pxr::HdDataSourceMaterialNetworkInterface network(
        GetId(), schema.GetContainer(), prim);
    translation_ = TranslateMaterial(network);
  } else {
    translation_ = TranslatedMaterial{
        .network = std::unexpected("no MaterialX or universal surface"),
        .unresolved = {},
        .unsupported_terminals = {},
    };
  }
  changed_ = Changed::kYes;
  counter_->Add();
  if (const scene::MaterialNetwork* const synced = network();
      synced != nullptr) {
    const std::size_t nodes = synced->nodes.size();
    UMBRA_LOG_TRACE(kUsd, "synced {} ({} node{})", GetId().GetString(), nodes,
                    nodes == 1 ? "" : "s");
  } else {
    UMBRA_LOG_TRACE(kUsd, "synced {}", GetId().GetString());
  }
}

const scene::MaterialNetwork* UMBRA_NULLABLE MaterialPrim::network() const {
  if (!translation_.has_value() || !translation_->network.has_value()) {
    return nullptr;
  }
  return &*translation_->network;
}

}  // namespace umbra::render::frontend::delegate
