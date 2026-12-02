// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set of a commit as it crosses the network, from the
// coordinator to each of its workers, as the payload of a kChangeSet
// message on the data connection
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md). A worker's
// devices commit it as the coordinator's do, so a worker builds the same
// render data, by the same ids, from it (see
// include/umbra/device/change_set.h for change sets, and
// docs/adr/0013-devices-render-from-their-own-memory.md for why each device
// holds its own copy).
//
// A change set is a view: spans and strings that point into the host
// copies of the render delegate. It crosses whole, every field of every
// prim it adds, updates and removes, in the order of the ChangeSet's
// members, with the fields of src/remote/wire.h: each array as its count
// and its elements' bytes, each string as its length and its bytes, each
// list of prims as its count and the prims one after another, each
// optional as a byte, 1 when a value follows, and each alternative of a
// variant as a byte, its index, then its value; every struct crosses
// member by member (src/remote/wire.h), in the order of its member list
// (include/umbra/device/members.h). Points, triangles and transforms
// cross as their numbers, the Float3s with their padding, which are the
// bytes of their arrays: the coordinator writes the host copies' arrays
// where they lie, joins them once into the bytes it sends every worker and
// keeps (src/remote/stage_copy.h), and the worker copies them, once, into
// arrays of its own that hold what the views of the change set it reads
// point into.

#ifndef UMBRA_REMOTE_CHANGE_SET_WIRE_H_
#define UMBRA_REMOTE_CHANGE_SET_WIRE_H_

#include <cstddef>
#include <expected>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote::internal {

// Values held for as long as the views into them, whatever their types:
// what a change set read from the network points into.
class Storage {
 public:
  // Holds `value` and gives it, at an address that stays put until the
  // storage is destroyed, moved or not.
  template <typename T>
  [[nodiscard]] const T& Keep(T value) UMBRA_LIFETIMEBOUND {
    kept_.push_back(std::make_shared<const T>(std::move(value)));
    // The element just kept holds a T: its control block destroys it as
    // one.
    return *static_cast<const T*>(kept_.back().get());
  }

  // Holds `items` and gives a view of them.
  template <typename T>
  [[nodiscard]] std::span<const T> KeepArray(std::vector<T> items)
      UMBRA_LIFETIMEBOUND {
    return Keep(std::move(items));
  }

 private:
  // Every value held, in the order it was kept, each destroyed as its own
  // type by its control block.
  std::vector<std::shared_ptr<const void>> kept_;
};

// A change set read apart; see below.
struct ChangeSetApart;

// A change set read from the network, with everything its views point
// into.
class ReceivedChangeSet {
 public:
  // The change set, valid as long as this object.
  [[nodiscard]] const device::ChangeSet& view() const UMBRA_LIFETIMEBOUND {
    return view_;
  }

 private:
  friend std::expected<ReceivedChangeSet, core::Error> ReadChangeSet(
      std::span<const std::byte> payload);
  friend std::expected<ChangeSetApart, core::Error> ReadChangeSetApart(
      std::span<const std::byte> payload);

  // The arrays and strings view_ points into.
  Storage storage_;
  // The change set.
  device::ChangeSet view_;
};

// The type of the prims of the kind that `kKind`, a member of ChangeSet,
// holds the changes of: device::Prototype for &ChangeSet::prototypes.
template <auto kKind>
using PrimOf = std::remove_cvref_t<
    decltype((std::declval<device::ChangeSet>().*kKind).added.front())>;

// A change set read apart (ReadChangeSetApart): each prim it adds or
// updates whole in storage of its own, so that whoever keeps one prim
// frees it alone.
struct ChangeSetApart {
  // The id counts, the removals and the prototypes updated in part; it
  // adds and updates nothing whole.
  ReceivedChangeSet rest;
  // Each prim added or updated whole, as the change set that adds it
  // alone, in the order of the payload: kind by kind, in the order of
  // ChangeSet's members, those added before those updated.
  std::vector<ReceivedChangeSet> prims;
};

// Writes `changes` into `out`. Its arrays are viewed in place, so the host
// copies the change set points into must outlive the send of the parts.
void WriteChangeSet(const device::ChangeSet& changes
                        UMBRA_LIFETIME_CAPTURE_BY(out),
                    WireWriter& out);

// Reads the change set WriteChangeSet wrote into `payload`, copying what
// it needs: the result does not point into `payload`. Fails with
// kOutOfRange when the payload is cut short, holds more than the change
// set, or holds a value no field takes.
[[nodiscard]] std::expected<ReceivedChangeSet, core::Error> ReadChangeSet(
    std::span<const std::byte> payload);

// Reads the change set WriteChangeSet wrote into `payload`, as ReadChangeSet
// does, apart: what it copies of each prim added or updated whole goes into
// that prim's own storage, so each array is copied once, as ReadChangeSet
// copies it. Fails as ReadChangeSet does.
[[nodiscard]] std::expected<ChangeSetApart, core::Error> ReadChangeSetApart(
    std::span<const std::byte> payload);

}  // namespace umbra::remote::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_CHANGE_SET_WIRE_H_
