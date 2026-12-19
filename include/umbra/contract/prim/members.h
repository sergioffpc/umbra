// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Member lists: each plain struct of the change set names its members once.
// Code that walks every member of a prim reads that list. This file owns the
// concept. The lists themselves lie beside the structs:
//
// - in the header of each kind of prim that
//   include/umbra/contract/prim/render_data.h includes;
// - in include/umbra/contract/prim/change_set.h.
//
// A walk does the same thing with each member of a prim, whatever the member
// is. For example, the change set check hashes each prim, member by member,
// into a digest (include/umbra/device/validation/change_set_check.h).
//
// C++23 cannot enumerate the members of a struct. So each struct T lists
// them by hand, in declaration order. The list is a function that
// argument-dependent lookup finds:
//
//   Members(const T& value)  the members of `value`, as a std::tuple of
//                            references to them, in declaration order.
//
// A walk applies itself to each element of that tuple. So every walk visits
// the same members, and no walk names a member itself. A member added to a
// struct reaches every walk through the struct's list.
//
// Two checks, at compile time, make sure the list leaves no member out:
//
// - Each list binds its struct with a structured binding that names every
//   member: `const auto& [id, path, ...] = value`. A structured binding must
//   name exactly as many members as the struct has. So a member added to the
//   struct but not to the binding fails to compile. The compiler names both
//   counts.
// - A walk static_asserts ListsEveryMember. That concept holds when the
//   struct cannot be built from the listed members plus one more value. If
//   the tuple left a member out, that extra value would fill it.
//
// The names in a list are the binding's own, in declaration order. The list
// hands on each member by position, whatever its name.
//
// The walks of a device's own copies of the prims do not use the lists
// (src/device/cpu/copies.h, src/device/gpu/backend/held.h). Each of them
// does its own work per member, which no shared visitor could do.

#pragma once

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// A struct with a member list: Members(value) gives its members.
template <typename T>
concept HasMembers = requires(const T& value) { Members(value); };

// The tuple of references Members gives for a T.
template <HasMembers T>
using MemberTuple = decltype(Members(std::declval<const T&>()));

// The number of members a T lists: every member it has.
template <HasMembers T>
inline constexpr std::size_t kMemberCount = std::tuple_size_v<MemberTuple<T>>;

// The type of the member of T at `index` in its list, as declared.
template <HasMembers T, std::size_t index>
using MemberType =
    std::remove_cvref_t<std::tuple_element_t<index, MemberTuple<T>>>;

namespace members_internal {

// A value that converts to any type: the one value more ListsEveryMember
// tries to build a struct with. Only declared, for unevaluated operands.
struct AnyValue {
  // Implicit, since a braced list copy-initializes an aggregate's members.
  // NOLINTBEGIN(cppcoreguidelines-explicit-constructor): see above.
  // NOLINTBEGIN(misc-explicit-constructor): see above.
  // NOLINTBEGIN(google-explicit-constructor): see above.
  template <typename U>
  operator U() const;
  // NOLINTEND(google-explicit-constructor)
  // NOLINTEND(misc-explicit-constructor)
  // NOLINTEND(cppcoreguidelines-explicit-constructor)
};

// Whether a T can be built from its listed members, at `kIndex`, plus one
// more value. True means the list leaves a member out.
template <typename T, std::size_t... kIndex>
constexpr bool CanTakeOneMore(std::index_sequence<kIndex...> /*indices*/) {
  return requires { T{std::declval<MemberType<T, kIndex>>()..., AnyValue()}; };
}

}  // namespace members_internal

// A struct whose list hands on every one of its members. Built from them, in
// order, the struct takes no further value.
template <typename T>
concept ListsEveryMember =
    HasMembers<T> && !members_internal::CanTakeOneMore<T>(
                         std::make_index_sequence<kMemberCount<T>>());

// Calls `visit` with each member of `value`, in the order of its list.
template <HasMembers T, typename Visit>
void ForEachMember(const T& value, const Visit& visit) {
  static_assert(ListsEveryMember<T>,
                "the member list of T leaves a member out");
  std::apply([&visit](const auto&... members) { (visit(members), ...); },
             Members(value));
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
