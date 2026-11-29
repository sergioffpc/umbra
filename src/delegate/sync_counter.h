// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the prims of the render delegate count their syncs into: the phase
// of the frame being synced, which the progress of the render shows. The
// prims live for the whole render, and each frame syncs in a phase of its
// own; so the prims share one counter, and the session points it at
// each frame's phase in turn. Hydra syncs prims in parallel, so counting
// must be safe from any thread; core::ProgressPhase is. When and how the
// sync runs is in src/delegate/hydra.h.

#ifndef UMBRA_DELEGATE_SYNC_COUNTER_H_
#define UMBRA_DELEGATE_SYNC_COUNTER_H_

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstdint>

#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// Counts syncs into the phase it is given, from any thread; counts nothing
// before it is given one.
class SyncCounter {
 public:
  // Counts the syncs that follow into `phase`, until another is given. Not
  // to be called while prims sync.
  void Begin(core::ProgressPhase& phase UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    phase_ = &phase;
  }

  // Counts nothing more, until another phase is given.
  void End() { phase_ = nullptr; }

  // Adds `count` syncs to the phase, if one is given; safe from any thread,
  // with Begin and End not running.
  void Add(std::uint64_t count) {
    if (phase_ != nullptr) {
      phase_->Add(count);
    }
  }

 private:
  // The phase counted into, owned by the frame being synced; null between
  // frames.
  core::ProgressPhase* UMBRA_NULLABLE phase_ = nullptr;
};

// Counts the sync of the prim at `prim_id` into `counter`, for a prim that is
// not a fallback, which has none, and logs it at the trace level. Hydra
// creates fallback prims itself, outside the stage, so they are not part of
// the sync's progress.
inline void CountSync(SyncCounter* UMBRA_NULLABLE counter,
                      const pxr::SdfPath& prim_id) {
  if (counter == nullptr) {
    return;
  }
  counter->Add(1);
  UMBRA_LOG_TRACE(kUsd, "synced {}", prim_id.GetString());
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_SYNC_COUNTER_H_
