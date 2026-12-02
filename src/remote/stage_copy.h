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
// in host memory, from the bytes of each change set it sends: each change
// set applies to the copy as to a device's, a prim added or updated whole
// replacing what the copy held under its id, a prototype updated in part
// keeping the members its change flags do not name, and a prim removed
// dropping out. Each prim is held in storage of its own, read from the
// bytes apart from the others (src/remote/change_set_wire.h), so a prim
// updated or removed frees what it held, and the copy holds the stage once,
// however many commits built it. Workers applies a commit to the copy once
// no product of an earlier frame is in progress, so that the snapshot holds
// the oldest frame a late worker may still render
// (include/umbra/remote/workers.h).
//
// The first change set applied is itself a snapshot: it adds every prim to
// devices that held nothing. So the copy keeps its bytes, the same bytes
// Workers sent, as they are, and reads them into prims only once a second
// change set applies, or a rebuild needs the prims. Until then a snapshot
// is those bytes, shared with whatever sends it, and the coordinator holds
// the stage once beside the render delegate's host copies, its own devices'
// render data aside; a render of one frame never reads them. Once read, the
// bytes are freed as soon as nothing sends them any more, and the prims
// hold the stage once in their place.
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

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include "change_set_wire.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote::internal {

// The stage as of the last change set applied: the first change set's
// bytes, or a copy of every prim the devices hold, by id, and the id
// counts. Not thread-safe: its owner guards it.
class StageCopy {
 public:
  // Bytes of a payload, shared by whatever keeps or sends them.
  using Bytes = std::shared_ptr<const std::vector<std::byte>>;

  // Applies the change set WriteChangeSet wrote into `payload`, as a
  // device commits it: its removals, then its updates and additions, each
  // prim read into storage of its own; the first is kept as its bytes. A
  // payload that does not read is a fault that ends the process: the
  // coordinator wrote it.
  void Apply(Bytes payload);

  // The snapshot: the change set of every prim held, each added, with the
  // id counts of the last change set applied, as WriteChangeSet lays it
  // out. The first change set's bytes while the copy holds only them;
  // otherwise written into bytes of its own, one more copy of the stage, so
  // that the copy may change while it is sent.
  [[nodiscard]] Bytes Snapshot() const;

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
  // `later`, the change sets of the frames after it, in order. Reads the
  // first change set into prims if it has not been.
  [[nodiscard]] HeldIds HeldAfter(std::span<const device::ChangeSet> later);

  // Writes into `out` the rebuild of a device that holds `held`: the
  // snapshot, which also removes every id of `held`. Its arrays view the
  // copy and `held` in place, so neither may change until the parts are
  // sent. Reads the first change set into prims if it has not been.
  void WriteRebuild(const HeldIds& held,
                    WireWriter& out UMBRA_LIFETIME_CAPTURE_BY_THIS);

 private:
  // Reads first_, if the copy holds it, into prims.
  void Unfold();

  // Applies `payload` to the prims held.
  void ApplyToPrims(std::span<const std::byte> payload);

  // Puts `prim`, the change set that adds one prim alone, as
  // ReadChangeSetApart reads it, among the prims of its kind, under its id.
  void Adopt(ReceivedChangeSet prim);

  // Writes into `out` the change set of every prim held, each added, with
  // the id counts, and the removal of `held`'s ids, when given.
  void WritePrims(const HeldIds* UMBRA_NULLABLE held,
                  WireWriter& out UMBRA_LIFETIME_CAPTURE_BY_THIS) const;

  // The prims of one kind held, by id, each the only prim its change set
  // adds.
  template <typename Id>
  using Held = std::map<Id, ReceivedChangeSet>;

  // What the copy holds of the stage.
  enum class Holds : std::uint8_t {
    // Nothing: no change set was applied.
    kNothing,
    // The first change set applied, as its bytes, first_.
    kFirst,
    // The prims below, first_ read into them.
    kPrims,
  };

  // What the copy holds now.
  Holds holds_ = Holds::kNothing;
  // The first change set applied, as its bytes, while holds_ is kFirst;
  // null otherwise.
  Bytes first_;
  // The id counts of the last change set applied, once first_ is read.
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
