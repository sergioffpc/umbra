// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The material prim: the object that Hydra creates for each material of the
// scene. At each sync, it translates the material's network, and holds the
// result as its host copy. include/umbra/render/frontend/delegate/material.h
// explains what a material is, and how its network translates.

#pragma once

#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/delegate/material.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// A Material prim. Its sync translates its network for MaterialX or the
// universal render context.
class MaterialPrim final : public pxr::HdMaterial {
 public:
  // Counts each sync into `counter`. A fallback prim has a null `counter`.
  MaterialPrim(const pxr::SdfPath& prim_id,
               SyncCounter* UMBRA_NULLABLE counter);

  // Returns every bit, because a material translates its whole network at
  // each sync.
  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  // Translates its network (HdSprim's contract), unless it is a fallback
  // prim.
  void Sync(pxr::HdSceneDelegate* scene_delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // The translation once synced, or the error that stops the render. Before
  // a sync and after the commit, the translation's network is the error
  // "not synced".
  [[nodiscard]] const std::expected<TranslatedMaterial, base::core::Error>&
  translation() const UMBRA_LIFETIMEBOUND {
    return translation_;
  }
  // The network, the prim's host copy, when it translates. Null otherwise.
  [[nodiscard]] const scene::MaterialNetwork* UMBRA_NULLABLE
  network() const UMBRA_LIFETIMEBOUND;
  // Whether the prim synced since its host copy was last committed.
  [[nodiscard]] bool IsChanged() const { return changed_ == Changed::kYes; }
  // Frees the host copy, once committed. The prim is then as before its
  // sync.
  void FreeHostCopy();

 private:
  // Whether the prim synced since its host copy was last committed. The
  // commit takes only the materials that did.
  enum class Changed : std::uint8_t { kNo, kYes };

  // Where the prim counts its syncs. Null for a fallback prim, which
  // translates nothing.
  SyncCounter* UMBRA_NULLABLE counter_;
  // See Changed.
  Changed changed_ = Changed::kNo;
  // See translation().
  std::expected<TranslatedMaterial, base::core::Error> translation_;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
