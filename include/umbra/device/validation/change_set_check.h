// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set check checks each change set that the render delegate
// builds, against what the change sets before it gave. A change set that the
// render delegate gets wrong then fails the commit, with a message that names
// the first inconsistency. Without the check, a device would render the
// wrong prim instead. Change sets, and how their ids apply, are explained in
// include/umbra/contract/prim/change_set.h and
// include/umbra/device/memory/id_table.h.
//
// The ledger keeps a check when the device component logs at debug level as
// the ledger is made (include/umbra/render/frontend/commit/ledger.h). The
// committer then runs the check on each change set, before any device commits
// it (src/render/frontend/commit/commit.cc).
//
// The check's digest of what it holds names the prims by their paths and
// texture files, never by their ids. The render delegate assigns and reuses
// ids in an order of its own. Two checks hold the same prims with the same
// values exactly when their digests are equal, up to the collisions of a
// 64-bit hash. This holds for two renders of one stage. It holds too for one
// stage committed whole and the same stage reached by updates.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/prim/change_set.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation {

// Is the tag of the change sets a check has checked, consistent or not.
struct ChangeSetTag {
  using Rep = std::uint64_t;
};

// A record of the prims that every device holds once it has committed the
// checked change sets. Of each prim, the record keeps:
//
// - its path;
// - the sizes that its updates are checked against;
// - its references to other prims;
// - a digest of each of its parts.
//
// The check applies each change set to that record, and checks these rules:
//
// 1. Every id is below its kind's count. An id is added only when no prim
//    holds it, and updated or removed only when a prim holds it.
// 2. Every reference to a prim of another kind names a held prim. The
//    change set's additions count as held, and its removals do not.
// 3. Every array has the right size. Motion samples are as long as each
//    other, indices are in range, and primvars are as many as their rate
//    asks. An updated prototype's arrays agree with the parts it keeps.
// 4. An updated prototype gives only the members that its flags name.
// 5. Every numeric array is aligned to kBufferAlignment.
//
// The check logs what it checks at debug level, as the device component. It
// logs each prim updated or removed, and then what it holds, with
// HeldDigest.
class ChangeSetCheck final {
 public:
  // A check that holds no prim, before the first change set.
  ChangeSetCheck();
  ChangeSetCheck(const ChangeSetCheck&) = delete;
  ChangeSetCheck& operator=(const ChangeSetCheck&) = delete;
  ChangeSetCheck(ChangeSetCheck&&) = delete;
  ChangeSetCheck& operator=(ChangeSetCheck&&) = delete;
  ~ChangeSetCheck();

  // Checks `changes` against what the change sets before it gave, and holds
  // what it applies. Fails with kInternal, naming the first inconsistency.
  // After a failure, the check holds what it held before.
  [[nodiscard]] std::expected<void, base::core::Error> Check(
      const contract::prim::ChangeSet& changes);

  // A 64-bit digest of the prims the check holds. The digest does not
  // depend on their ids. Two checks hold the same prims, with the same
  // values, when their digests are equal. It walks every prim held, so it
  // is not cheap.
  [[nodiscard]] std::uint64_t HeldDigest() const;

  // What the check keeps of the prims it holds. It is a table per kind, by
  // id, of their paths, sizes, references and digests, never their values.
  // It is public, and defined in the source, so that the helpers there can
  // name it.
  struct State;

 private:
  // What the check held after the last consistent change set. A check
  // replaces it only once the whole change set has passed.
  std::unique_ptr<State> state_;
  // The number of change sets checked, consistent or not. The log numbers
  // each change set by it, from 1.
  base::quantity::Count<ChangeSetTag> checked_;
};

}  // namespace umbra::device::validation

UMBRA_ASSUME_NONNULL_END
