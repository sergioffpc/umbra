// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a prim that umbra does not render is counted.
//
// 1. It asks Hydra for a first sync, by setting every dirty bit.
// 2. Its Sync reads nothing from the scene. It clears the bits, so that Hydra
//    does not sync the prim again until something changes. It notes that the
//    prim synced, and counts the sync into the phase.
// 3. Hydra may never sync the prim, as when the settings leave out its purpose.
//    The render delegate then counts it at the first commit
//    (src/render/frontend/delegate/hydra.cc). So the progress reaches its
//    total.

#include "umbra/render/frontend/delegate/unsupported_prim.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/render/frontend/delegate/sync_counter.h"

namespace umbra::render::frontend::delegate {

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
  const SyncTimer timer(counter_, contract::metric::PrimType::kUnsupported);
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

}  // namespace umbra::render::frontend::delegate
