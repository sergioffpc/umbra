// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The Material prim, which translates its network at each sync and holds
// the translation as its host copy. What a material is, and how its
// network translates: see src/delegate/material.h.

#pragma once

#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>
#include <expected>

#include "host_copy.h"
#include "material.h"
#include "sync_counter.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// A Material prim, synced: its network for MaterialX or the universal
// render context, translated.
class MaterialPrim final : public pxr::HdMaterial {
 public:
  // Counts its sync into `counter`, unless it is a fallback prim.
  MaterialPrim(const pxr::SdfPath& prim_id,
               SyncCounter* UMBRA_NULLABLE counter);

  // Every bit: a material translates its whole network at each sync.
  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  // Translates its network (HdSprim's contract), unless it is a fallback
  // prim.
  void Sync(pxr::HdSceneDelegate* scene_delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // Its translation once synced, or the error that stops the render.
  [[nodiscard]] const std::expected<TranslatedMaterial, core::Error>&
  translation() const UMBRA_LIFETIMEBOUND {
    return translation_;
  }
  // Its network, its host copy, when it translates; none otherwise.
  [[nodiscard]] const host::MaterialNetwork* UMBRA_NULLABLE
  network() const UMBRA_LIFETIMEBOUND;
  // Whether it synced since its host copy was last committed.
  [[nodiscard]] bool IsChanged() const { return changed_ == Changed::kYes; }
  // Frees its host copy, once committed: it is then as before its sync.
  void FreeHostCopy();

 private:
  // Whether it synced since its host copy was last committed: the commit
  // takes only the materials that did.
  enum class Changed : std::uint8_t { kNo, kYes };

  // Where it counts its syncs; null for a fallback prim, which translates
  // nothing.
  SyncCounter* UMBRA_NULLABLE counter_;
  // See Changed.
  Changed changed_ = Changed::kNo;
  // See translation(): "not synced" before a sync and after the commit.
  std::expected<TranslatedMaterial, core::Error> translation_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
