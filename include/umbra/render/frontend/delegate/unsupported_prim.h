// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// An rprim of a type umbra does not take, synced only to be counted.
//
// Hydra never tells a render delegate of prims whose rprim type it does not
// list. A stage of curves would then render empty, with no word why. So
// umbra lists the types it does not render: basis curves, points and
// volumes. Hydra creates a prim for each. The prim syncs nothing, but it is
// counted and reported in one warning.
// include/umbra/render/frontend/delegate/hydra.h explains Hydra's rprims and
// its sync.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/delegate/sync_counter.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// An rprim of a type umbra does not take (basisCurves, points, volume). It
// is synced only to be counted, so that it is reported.
class UnsupportedPrim final : public pxr::HdRprim {
 public:
  // Counts its sync into `counter`.
  UnsupportedPrim(pxr::TfToken type_id, const pxr::SdfPath& prim_id,
                  SyncCounter& counter);

  // Every scene dirty bit, so that Hydra syncs the prim once.
  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  // Reads nothing. Clears the dirty bits, marks the prim synced and counts
  // it.
  void Sync(pxr::HdSceneDelegate* delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits, const pxr::TfToken& repr) override;
  // None: the prim reads no primvar.
  [[nodiscard]] const pxr::TfTokenVector& GetBuiltinPrimvarNames()
      const override;

  // The prim's Hydra type, which the warning names: basisCurves, points or
  // volume.
  [[nodiscard]] const pxr::TfToken& type() const UMBRA_LIFETIMEBOUND {
    return type_;
  }
  // Whether Hydra synced the prim, which says whether its purpose is
  // rendered.
  [[nodiscard]] bool IsSynced() const { return synced_ == Synced::kSynced; }

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // names of the methods OpenUSD has rprims override.
  // The bits as they are. No bit depends on another, as nothing is read.
  [[nodiscard]] pxr::HdDirtyBits _PropagateDirtyBits(
      pxr::HdDirtyBits bits) const override;
  // Nothing: umbra draws no repr of the prim.
  void _InitRepr(const pxr::TfToken& repr,
                 pxr::HdDirtyBits* dirty_bits) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // Whether Hydra has synced the prim. Hydra does not sync an rprim whose
  // purpose the render settings leave out. kNotSynced means Hydra has not
  // synced the prim. kSynced means Hydra has synced it at least once.
  enum class Synced : std::uint8_t { kNotSynced, kSynced };

  // See type().
  pxr::TfToken type_;
  // What the prim counts its sync into. The counter outlives the prim.
  SyncCounter* counter_;
  // See IsSynced.
  Synced synced_ = Synced::kNotSynced;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
