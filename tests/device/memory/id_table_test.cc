// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the table in which a device keeps its prims by id, and of how the
// ids of a change set apply to it (include/umbra/device/memory/id_table.h). A
// device renders the right scene only when its table holds the same prims as
// the render delegate, which reads the scene. That holds when every id applies
// by the rules:
//
// - removals first;
// - then updates of held ids, each once;
// - then additions of free ids;
// - every id below its kind's count;
// - values that stay at their addresses as the table grows.
//
// The tests check each rule on its own. They check the change it makes, and
// the fault it reports when broken, with the id that the fault names.

#include "umbra/device/memory/id_table.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::memory {
namespace {

// A table of strings by light id. Any value type will do.
using Table = IdTable<std::string, contract::prim::LightId>;
// A count of light ids.
using LightIds = contract::prim::IdCount<contract::prim::LightId>;
// A count of prototype ids.
using PrototypeIds = contract::prim::IdCount<contract::prim::PrototypeId>;
// What a table holds, as (id, value) pairs, by id.
using Entries = std::vector<std::pair<std::uint32_t, std::string>>;

// A light with id `key` and every other member at its default.
contract::prim::Light LightOf(std::uint32_t key) {
  contract::prim::Light light;
  light.id = contract::prim::LightId{key};
  return light;
}

// A table of `count` ids that holds each value of `held` under its id.
Table TableOf(std::uint32_t count, const Entries& held) {
  Table table;
  table.Reserve(LightIds(count));
  for (const auto& [key, value] : held) {
    EXPECT_TRUE(table.Add(contract::prim::LightId{key}, value).has_value());
  }
  return table;
}

// The id and the value of everything `table` holds, by id.
Entries Held(const Table& table) {
  Entries held;
  table.ForEach([&](contract::prim::LightId key, const std::string& value) {
    held.emplace_back(std::to_underlying(key), value);
  });
  return held;
}

// The changes of lights that add `added`, update `updated` and remove
// `removed`.
contract::prim::Changes<contract::prim::Light, contract::prim::LightId>
LightChanges(std::span<const contract::prim::Light> added,
             std::span<const contract::prim::Light> updated,
             std::span<const contract::prim::LightId> removed) {
  return {
      .added = added,
      .updated = updated,
      .removed = removed,
  };
}

// What `table` holds under `key`, or "(none)".
std::string HeldAt(const Table& table, contract::prim::LightId key) {
  const std::string* const held = table.Find(key);
  return held == nullptr ? std::string("(none)") : *held;
}

// Expects `status` to fail with `fault`, naming id `key`.
void ExpectFault(const IdStatus& status, IdFault fault, std::uint32_t key) {
  ASSERT_FALSE(status.has_value());
  EXPECT_EQ(status.error().fault, fault);
  EXPECT_EQ(status.error().id, key);
}

// Expects `table` to have room for the ids below `count`, and for no other.
// The table does not tell its size, so the function tries to add to a copy of
// it. The last id below `count` must not fail with kOutOfRange, and the id
// `count` must.
void ExpectRoomFor(Table table, std::uint32_t count) {
  if (count > 0) {
    const IdStatus last = table.Add(contract::prim::LightId{count - 1}, "last");
    EXPECT_TRUE(last.has_value() || last.error().fault != IdFault::kOutOfRange)
        << "no room for id " << (count - 1);
  }
  ExpectFault(table.Add(contract::prim::LightId{count}, "beyond"),
              IdFault::kOutOfRange, count);
}

// A value added is found under its id, and under no other. A table of 3 ids
// that holds id 1 finds "one" there, and nothing at ids 0 and 2.
TEST(IdTableTest, HoldsWhatIsAddedUnderItsId) {
  Table table = TableOf(3, {{1, "one"}});

  EXPECT_TRUE(table.Contains(contract::prim::LightId{1}));
  EXPECT_FALSE(table.Contains(contract::prim::LightId{0}));
  EXPECT_EQ(HeldAt(table, contract::prim::LightId{1}), "one");
  EXPECT_EQ(table.Find(contract::prim::LightId{2}), nullptr);
  ExpectRoomFor(table, 3);
}

// An id the table has no room for holds nothing. A table of 2 ids finds
// nothing at id 7.
TEST(IdTableTest, FindsNothingOutOfRange) {
  const Table table = TableOf(2, {});

  EXPECT_EQ(table.Find(contract::prim::LightId{7}), nullptr);
  EXPECT_FALSE(table.Contains(contract::prim::LightId{7}));
}

// Adding a held id fails with kAddedHeld, and keeps the held value. Adding
// id 0 again keeps "zero".
TEST(IdTableTest, RefusesToAddAnIdHeld) {
  Table table = TableOf(2, {{0, "zero"}});

  ExpectFault(table.Add(contract::prim::LightId{0}, "again"),
              IdFault::kAddedHeld, 0);
  EXPECT_EQ(HeldAt(table, contract::prim::LightId{0}), "zero");
}

// Adding an id the table has no room for fails with kOutOfRange. A table of
// 2 ids refuses id 2.
TEST(IdTableTest, RefusesToAddAnIdOutOfRange) {
  Table table = TableOf(2, {});

  ExpectFault(table.Add(contract::prim::LightId{2}, "two"),
              IdFault::kOutOfRange, 2);
}

// Removing a held id frees it. Removing it again fails with
// kRemovedNotHeld, and removing an id out of range fails with kOutOfRange.
TEST(IdTableTest, RemovesAnIdHeld) {
  Table table = TableOf(2, {{1, "one"}});

  EXPECT_TRUE(table.Remove(contract::prim::LightId{1}).has_value());
  EXPECT_FALSE(table.Contains(contract::prim::LightId{1}));
  ExpectFault(table.Remove(contract::prim::LightId{1}),
              IdFault::kRemovedNotHeld, 1);
  ExpectFault(table.Remove(contract::prim::LightId{5}), IdFault::kOutOfRange,
              5);
}

// A held value keeps its address when the table grows. The address of id 0
// survives a Reserve to 1000 ids, which reallocates the slots.
TEST(IdTableTest, KeepsAValueWhereItIsWhenItGrows) {
  Table table = TableOf(1, {{0, "zero"}});
  const std::string* const before = table.Find(contract::prim::LightId{0});

  table.Reserve(LightIds(1000));

  EXPECT_EQ(table.Find(contract::prim::LightId{0}), before);
  ExpectRoomFor(table, 1000);
}

// Reserve never shrinks the table. A table of 4 ids keeps its room, and id
// 3, after a Reserve of 2.
TEST(IdTableTest, NeverShrinksWhenItReserves) {
  Table table = TableOf(4, {{3, "three"}});

  table.Reserve(LightIds(2));

  ExpectRoomFor(table, 4);
  EXPECT_TRUE(table.Contains(contract::prim::LightId{3}));
}

// ForEach visits the held ids in increasing order. Ids 3 and 1, added in
// that order, are visited as 1 and then 3.
TEST(IdTableTest, VisitsWhatItHoldsByIdInOrder) {
  const Table table = TableOf(4, {{3, "three"}, {1, "one"}});

  EXPECT_EQ(Held(table), (Entries{{1, "one"}, {3, "three"}}));
}

// A copy is deep. Changing the copy's value leaves the original's as it
// was.
TEST(IdTableTest, CopiesWhatItHolds) {
  const Table table = TableOf(2, {{1, "one"}});

  Table copy(table);
  std::string* const held = copy.Find(contract::prim::LightId{1});
  if (held != nullptr) {
    *held = "changed";
  }

  EXPECT_EQ(HeldAt(table, contract::prim::LightId{1}), "one");
  EXPECT_EQ(Held(copy), (Entries{{1, "changed"}}));
}

// Shrink drops the room above an id count that every held id is below. A
// table of 4 ids that holds id 1 shrinks to 2 ids.
TEST(IdTableTest, ShrinksToAnIdCountAboveWhatItHolds) {
  Table table = TableOf(4, {{1, "one"}});

  EXPECT_TRUE(table.Shrink(LightIds(2)).has_value());
  ExpectRoomFor(table, 2);
  EXPECT_TRUE(table.Contains(contract::prim::LightId{1}));
}

// Shrink below a held id fails with kHeldOutOfRange, and keeps the room. A
// table that holds id 3 refuses to shrink to 2 ids.
TEST(IdTableTest, RefusesToShrinkBelowAnIdHeld) {
  Table table = TableOf(4, {{3, "three"}});

  ExpectFault(table.Shrink(LightIds(2)), IdFault::kHeldOutOfRange, 3);
  ExpectRoomFor(table, 4);
}

// Clear drops every value, and the room for every id.
TEST(IdTableTest, DropsEverythingWhenCleared) {
  Table table = TableOf(2, {{0, "zero"}});

  table.Clear();

  EXPECT_FALSE(table.Contains(contract::prim::LightId{0}));
  ExpectRoomFor(table, 0);
}

// ApplyIds removes, then checks the updates, then adds. Id 0 is removed and
// added back in one change set, which only the removals-first order allows.
TEST(ApplyIdsTest, RemovesThenChecksTheUpdatesThenAdds) {
  Table table = TableOf(3, {{0, "zero"}, {1, "one"}});
  const std::array added = {LightOf(0), LightOf(2)};
  const std::array updated = {LightOf(1)};
  const std::array removed = {contract::prim::LightId{0}};
  EXPECT_TRUE(
      ApplyIds(LightChanges(added, updated, removed), LightIds(3), table)
          .has_value());

  // The added ids hold a value made anew. The updated id keeps its own.
  EXPECT_EQ(Held(table), (Entries{{0, ""}, {1, "one"}, {2, ""}}));
}

// ApplyIds makes room for the kind's id count. An empty table, given a count
// of 5, holds the added id 4.
TEST(ApplyIdsTest, GrowsTheTableToTheIdCount) {
  Table table;
  const std::array added = {LightOf(4)};

  EXPECT_TRUE(
      ApplyIds(LightChanges(added, {}, {}), LightIds(5), table).has_value());

  ExpectRoomFor(table, 5);
  EXPECT_TRUE(table.Contains(contract::prim::LightId{4}));
}

// An id not below the id count fails with kOutOfRange, even when the table
// has room for it. Id 5 fails against a count of 4, in a table of 8 ids.
TEST(ApplyIdsTest, RefusesAnIdNotBelowTheCount) {
  Table table = TableOf(8, {});
  const std::array added = {LightOf(5)};

  ExpectFault(ApplyIds(LightChanges(added, {}, {}), LightIds(4), table),
              IdFault::kOutOfRange, 5);
}

// Removing an id that is not held fails with kRemovedNotHeld, naming id 1.
TEST(ApplyIdsTest, RefusesToRemoveAnIdNotHeld) {
  Table table = TableOf(2, {});
  const std::array removed = {contract::prim::LightId{1}};

  ExpectFault(ApplyIds(LightChanges({}, {}, removed), LightIds(2), table),
              IdFault::kRemovedNotHeld, 1);
}

// Updating a removed id fails with kUpdatedNotHeld. The removals apply
// first, so the update finds id 1 no longer held.
TEST(ApplyIdsTest, RefusesToUpdateAnIdRemoved) {
  Table table = TableOf(2, {{1, "one"}});
  const std::array updated = {LightOf(1)};
  const std::array removed = {contract::prim::LightId{1}};

  ExpectFault(ApplyIds(LightChanges({}, updated, removed), LightIds(2), table),
              IdFault::kUpdatedNotHeld, 1);
}

// Updating an id twice in one change set fails with kUpdatedTwice, naming
// id 1.
TEST(ApplyIdsTest, RefusesToUpdateAnIdTwice) {
  Table table = TableOf(2, {{1, "one"}});
  const std::array updated = {LightOf(1), LightOf(1)};

  ExpectFault(ApplyIds(LightChanges({}, updated, {}), LightIds(2), table),
              IdFault::kUpdatedTwice, 1);
}

// Adding a held id fails with kAddedHeld, naming id 1.
TEST(ApplyIdsTest, RefusesToAddAnIdHeld) {
  Table table = TableOf(2, {{1, "one"}});
  const std::array added = {LightOf(1)};

  ExpectFault(ApplyIds(LightChanges(added, {}, {}), LightIds(2), table),
              IdFault::kAddedHeld, 1);
}

// An updated prototype's id is the id of the prototype it carries. An update
// of id 0, not held, faults, though id 1 is held.
TEST(ApplyIdsTest, ReadsTheIdsOfUpdatedPrototypes) {
  IdTable<int, contract::prim::PrototypeId> table;
  table.Reserve(PrototypeIds(2));
  ASSERT_TRUE(table.Add(contract::prim::PrototypeId{1}, 7).has_value());
  contract::prim::Prototype prototype;
  prototype.id = contract::prim::PrototypeId{0};
  const std::array updated = {
      contract::prim::UpdatedPrototype{
          .prototype = prototype,
          .changes = contract::prim::ChangeFlags::kPoints,
      },
  };
  const contract::prim::PrototypeChanges changes{
      .added = {},
      .updated = updated,
      .removed = {},
  };

  ExpectFault(ApplyIds(changes, PrototypeIds(2), table),
              IdFault::kUpdatedNotHeld, 0);
}

}  // namespace
}  // namespace umbra::device::memory
