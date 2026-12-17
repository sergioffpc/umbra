// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How an unsupported rprim is counted.
//
// 1. It asks Hydra for a first sync with every scene dirty bit set.
// 2. Its Sync reads nothing from the scene.
//    a. Sync clears those bits, so Hydra does not sync the prim again until
//       something changes.
//    b. Sync records that the prim synced, and counts the sync into the
//       phase.
// 3. If Hydra never synced the prim, the render delegate counts it at the
//    first commit (see src/delegate/hydra.cc). So every prim created is
//    counted exactly once.

#include "unsupported_prim.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <utility>

#include "sync_counter.h"
#include "umbra/core/safety.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::delegate::internal {

UnsupportedPrim::UnsupportedPrim(pxr::TfToken type_id,
                                 const pxr::SdfPath& prim_id,
                                 SyncCounter& counter)
    : pxr::HdRprim(prim_id), type_(std::move(type_id)), counter_(&counter) {}

pxr::HdDirtyBits UnsupportedPrim::GetInitialDirtyBitsMask() const {
  return pxr::HdChangeTracker::AllSceneDirtyBits;
}

void UnsupportedPrim::Sync(pxr::HdSceneDelegate* /*delegate*/,
                           pxr::HdRenderParam* UMBRA_NULLABLE /*render_param*/,
                           pxr::HdDirtyBits* dirty_bits,
                           const pxr::TfToken& /*repr*/) {
  const SyncTimer timer(counter_, render::PrimType::kUnsupported);
  *dirty_bits &= ~pxr::HdChangeTracker::AllSceneDirtyBits;
  synced_ = Synced::kSynced;
  CountSync(counter_, GetId());
}

const pxr::TfTokenVector& UnsupportedPrim::GetBuiltinPrimvarNames() const {
  static const pxr::TfTokenVector kNames;
  return kNames;
}

pxr::HdDirtyBits UnsupportedPrim::_PropagateDirtyBits(
    pxr::HdDirtyBits bits) const {
  return bits;
}

void UnsupportedPrim::_InitRepr(const pxr::TfToken& /*repr*/,
                                pxr::HdDirtyBits* /*dirty_bits*/) {
  // umbra draws no repr. The prim only counts.
}

}  // namespace umbra::delegate::internal
