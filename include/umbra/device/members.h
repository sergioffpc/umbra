// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Member lists: how the plain structs of the change set name their members
// once, for the code that walks every member of a prim. This file owns the
// concept; the lists themselves lie beside the structs, in
// include/umbra/device/render_data.h and include/umbra/device/change_set.h.
//
// Several parts of umbra walk a prim member by member and do the same thing
// with each, whatever the member is: the wire writes a change set member by
// member for a worker to read back (src/remote/change_set_wire.h), and the
// diagnostic device hashes each prim member by member into a digest
// (include/umbra/device/diagnostic_device.h). C++23 cannot enumerate the
// members of a struct, so each struct T lists them by hand, in the order
// they are declared, as a function found by argument-dependent lookup:
//
//   Members(const T& value)  the members of `value`, as a std::tuple of
//                            references to them, in declaration order.
//
// A walk applies itself to each element of that tuple, and a reader builds
// a T from values of the tuple's types, in order. So every walk visits the
// same members, and a walk names no member itself: a member added to a
// struct reaches every walk through its list.
//
// The list cannot forget a member, which two checks see to as umbra
// compiles:
//
// - Each list binds its struct with a structured binding that names every
//   member, `const auto& [id, path, ...] = value`, and a structured
//   binding must name exactly as many members as the struct has: a member
//   added to the struct and not to the binding fails to compile, the
//   compiler naming both counts.
// - A walk static_asserts ListsEveryMember: that the struct cannot be
//   built from the members its list hands on and one value more, which it
//   could if a member were left out of the tuple the binding hands on.
//
// The names are the binding's own, given in declaration order; what the
// list hands on is each member, by position, whatever its name.
//
// The walks of a device's own copies of the prims (src/device/cpu/copies.h,
// src/device/gpu/backend/held.h) are not written over the lists: each does
// work of its own per member, which no visitor shares.

#ifndef UMBRA_DEVICE_MEMBERS_H_
#define UMBRA_DEVICE_MEMBERS_H_

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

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

// Whether a T can be built from the members its list hands on, at
// `kIndex`, then one value more: whether its list leaves a member out.
template <typename T, std::size_t... kIndex>
constexpr bool CanTakeOneMore(std::index_sequence<kIndex...> /*indices*/) {
  return requires { T{std::declval<MemberType<T, kIndex>>()..., AnyValue()}; };
}

}  // namespace members_internal

// A struct whose list hands on every one of its members: built from them,
// in order, it takes no value more.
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

// The T whose member at each index I of its list is `make` called with
// std::integral_constant<std::size_t, I>. `make` is called in the order of
// the list, as a reader that takes the members from a stream in that order
// needs: the elements of a braced initializer are evaluated in order.
template <HasMembers T, typename Make>
[[nodiscard]] T FromMembers(const Make& make) {
  static_assert(ListsEveryMember<T>,
                "the member list of T leaves a member out");
  return [&make]<std::size_t... kIndex>(std::index_sequence<kIndex...>) {
    return T{make(std::integral_constant<std::size_t, kIndex>())...};
  }(std::make_index_sequence<kMemberCount<T>>());
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_MEMBERS_H_
