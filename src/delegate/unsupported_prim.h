// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// An rprim of a type umbra does not take, synced only to be counted.
//
// A render delegate that does not list an rprim type is never told such
// prims exist, so a stage of curves would render empty with no word why.
// umbra lists the types it does not render (basis curves, points, volumes)
// to have Hydra create a prim for each, which syncs nothing but is counted
// and reported in one warning. Hydra's rprims and its sync are explained in
// src/delegate/hydra.h.

#ifndef UMBRA_DELEGATE_UNSUPPORTED_PRIM_H_
#define UMBRA_DELEGATE_UNSUPPORTED_PRIM_H_

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>

#include "sync_counter.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// An rprim of a type umbra does not take (basisCurves, points, volume):
// synced only to be counted, so that it is reported.
class UnsupportedPrim final : public pxr::HdRprim {
 public:
  // Counts its sync into `counter`.
  UnsupportedPrim(pxr::TfToken type_id, const pxr::SdfPath& prim_id,
                  SyncCounter& counter);

  // Every scene dirty bit, so that Hydra syncs it once.
  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  // Reads nothing: clears its dirty bits, marks it synced and counts it.
  void Sync(pxr::HdSceneDelegate* delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits, const pxr::TfToken& repr) override;
  // None: it reads no primvar.
  [[nodiscard]] const pxr::TfTokenVector& GetBuiltinPrimvarNames()
      const override;

  // Its Hydra type, which the warning names: basisCurves, points or volume.
  [[nodiscard]] const pxr::TfToken& type() const UMBRA_LIFETIMEBOUND {
    return type_;
  }
  // Whether Hydra synced it: whether its purpose is rendered.
  [[nodiscard]] bool IsSynced() const { return synced_ == Synced::kSynced; }

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // names of the methods OpenUSD has rprims override.
  // The bits as they are: none depends on another, as nothing is read.
  [[nodiscard]] pxr::HdDirtyBits _PropagateDirtyBits(
      pxr::HdDirtyBits bits) const override;
  // Nothing: umbra draws no repr of it.
  void _InitRepr(const pxr::TfToken& repr,
                 pxr::HdDirtyBits* dirty_bits) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // Whether Hydra has synced it: it does not sync an rprim whose purpose
  // the render settings leave out.
  enum class Synced : std::uint8_t { kNotSynced, kSynced };

  // See type().
  pxr::TfToken type_;
  // What it counts its sync into; outlives it.
  SyncCounter* counter_;
  // See IsSynced.
  Synced synced_ = Synced::kNotSynced;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_UNSUPPORTED_PRIM_H_
