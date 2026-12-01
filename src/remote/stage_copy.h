// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The coordinator's copy of the stage as of a commit, from which a worker
// that joins a run in progress gets its snapshot
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md). This file
// owns the theory of snapshots; change sets, and how a device applies
// them, are in include/umbra/device/change_set.h.
//
// A worker builds its render data from the change sets the coordinator
// sends it, each the difference from the commit before. One that joins
// after the first commit has missed those before it, and a later change
// set would update or remove prims it never held. So it first receives a
// snapshot: the change set of the whole stage as of a commit, every
// prim the devices hold added under its id, with the id counts of that
// commit. Applied to a device that holds nothing, it leaves the device
// holding what every device of the run holds; the change sets of later
// commits then apply to it as to any.
//
// Nothing of the render delegate outlives a commit to build it from: the
// ledger keeps only ids, and the host copies are freed once every device
// has committed (src/delegate/host_copy.h). So the coordinator's Workers,
// a device of the render, keeps a copy of every prim as any device does,
// in host memory: each change set it commits applies to the copy as to a
// device's, a prim added or updated whole replacing what the copy held under
// its id, a prototype updated in part keeping the members its change flags
// do not name, and a prim removed dropping out. Each prim is held in
// storage of its own, read back from its own bytes on the wire
// (src/remote/change_set_wire.h), so a prim updated or removed frees what
// it held, and the copy holds the stage once, however many commits built
// it. Workers applies a commit to the copy once no product of an earlier
// frame is in progress, so that the snapshot holds the oldest frame a late
// worker may still render (include/umbra/remote/workers.h).
//
// The same snapshot takes a worker back to that frame
// (docs/adr/0027-devices-run-one-frame-ahead.md): one whose devices have
// moved on to the next frame, and must render passes returned to the frame
// before, which no worker holds any more. Change sets only move render data
// forward, so the worker rebuilds it instead: a rebuild is the snapshot,
// with the removal of every prim the worker's devices hold at their frame,
// which the copy finds by applying to its own ids the change sets sent
// after it. Applied by the rules of include/umbra/device/id_table.h, the
// removals first, it leaves the devices holding the copy's frame, and the
// change sets after it, sent again, move them forward once more.

#ifndef UMBRA_REMOTE_STAGE_COPY_H_
#define UMBRA_REMOTE_STAGE_COPY_H_

#include <map>
#include <span>
#include <vector>

#include "change_set_wire.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote::internal {

// The stage as of the last change set applied: a copy of every prim the devices
// hold, by id, and the id counts. Not thread-safe: its owner guards it.
class StageCopy {
 public:
  // Applies `changes`, as a device commits them: its removals, then its
  // updates and additions, copied whole into storage of the copy's own.
  void Apply(const device::ChangeSet& changes);

  // Writes the snapshot into `out`: the change set of every prim held,
  // each added, with the id counts of the last change set applied, as
  // WriteChangeSet lays it out. Its arrays are viewed in place, so the copy
  // must not change until the parts are sent.
  void WriteSnapshot(WireWriter& out UMBRA_LIFETIME_CAPTURE_BY_THIS) const;

  // The ids of the prims a device holds, by kind, in no order.
  struct HeldIds {
    // The prototypes': the meshes, each with the instances that place it.
    std::vector<device::PrototypeId> prototypes;
    // The lights'.
    std::vector<device::LightId> lights;
    // The materials'.
    std::vector<device::MaterialId> materials;
    // The cameras'.
    std::vector<device::CameraId> cameras;
    // The textures'.
    std::vector<device::TextureId> textures;
  };

  // The ids a device holds once it has committed the copy's frame, then
  // `later`, the change sets of the frames after it, in order.
  [[nodiscard]] HeldIds HeldAfter(
      std::span<const device::ChangeSet> later) const;

  // Writes into `out` the rebuild of a device that holds `held`: the
  // snapshot, as WriteSnapshot writes it, which also removes every id of
  // `held`. Its arrays view the copy and `held` in place, so neither may
  // change until the parts are sent.
  void WriteRebuild(const HeldIds& held,
                    WireWriter& out UMBRA_LIFETIME_CAPTURE_BY_THIS) const;

 private:
  // The prims of one kind held, by id, each the only prim its change set
  // adds.
  template <typename Id>
  using Held = std::map<Id, ReceivedChangeSet>;

  // The id counts of the last change set applied.
  device::IdCounts ids_;
  // The prims held, by kind.
  Held<device::PrototypeId> prototypes_;
  Held<device::LightId> lights_;
  Held<device::MaterialId> materials_;
  Held<device::CameraId> cameras_;
  Held<device::TextureId> textures_;
};

}  // namespace umbra::remote::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_STAGE_COPY_H_
