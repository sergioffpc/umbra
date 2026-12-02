// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set check: a check of each change set the render delegate
// builds, against what the change sets before it gave. The committer runs it
// on each change set, before any device commits it (src/delegate/commit.cc),
// when the device component logs at debug level as the ledger is made
// (src/delegate/ledger.h), so that a change set the render delegate gets
// wrong fails the commit with a message that names the first inconsistency,
// instead of a device rendering the wrong prim. Change sets and how their
// ids apply are explained in include/umbra/device/change_set.h and
// include/umbra/device/id_table.h.
//
// Its digest of what it holds identifies the prims by their paths and
// texture files, never by their ids, which the render delegate assigns and
// reuses in an order of its own: two renders of one stage, or one stage
// committed whole and the same stage reached by updates, hold the same
// prims with the same values exactly when their digests are equal (up to
// the collisions of a 64-bit hash).

#ifndef UMBRA_DEVICE_CHANGE_SET_CHECK_H_
#define UMBRA_DEVICE_CHANGE_SET_CHECK_H_

#include <cstdint>
#include <expected>
#include <memory>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// A record of the prims every device holds once it has committed the change
// sets checked: of each prim, its path, the sizes its updates are checked
// against, its references to other prims, and a digest of each of its parts.
// Each change set checked is applied to that record and checked: every id
// below its kind's count, added only when held by none, updated or removed
// only when held; every reference to a prim of another kind resolving to one
// held once the change set's additions are applied and its removals are
// not; the sizes of every array (motion samples as long as each other,
// indices in range, primvars as many as their rate asks), those of an
// updated prototype against the parts it keeps; an updated prototype giving
// only the members its flags name; and every numeric array aligned to
// kBufferAlignment. It logs what it checks at debug level, as the device
// component, each prim updated or removed with it, and then what it holds,
// with HeldDigest.
class ChangeSetCheck final {
 public:
  // A check that holds no prim, before the first change set.
  ChangeSetCheck();
  ChangeSetCheck(const ChangeSetCheck&) = delete;
  ChangeSetCheck& operator=(const ChangeSetCheck&) = delete;
  ChangeSetCheck(ChangeSetCheck&&) = delete;
  ChangeSetCheck& operator=(ChangeSetCheck&&) = delete;
  ~ChangeSetCheck();

  // Checks `changes` against what the change sets before it gave, and
  // holds what it applies. Fails with kInternal, naming the first
  // inconsistency, and then holds what it held before.
  [[nodiscard]] std::expected<void, core::Error> Check(
      const ChangeSet& changes);

  // A 64-bit digest of the prims it holds, which does not depend on their
  // ids: two checks hold the same prims, with the same values, when their
  // digests are equal. Walks every prim held, so not cheap.
  [[nodiscard]] std::uint64_t HeldDigest() const;

  // What it keeps of the prims it holds: a table per kind, by id, of their
  // paths, sizes, references and digests, never their values. Public, and
  // defined in the source, so that its helpers there can name it.
  struct State;

 private:
  // What it held after the last change set that was consistent; a check
  // replaces it only once the whole change set has passed.
  std::unique_ptr<State> state_;
  // The change sets it checked, consistent or not; its log numbers each
  // change set by it, from 1.
  std::uint64_t checked_ = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CHANGE_SET_CHECK_H_
