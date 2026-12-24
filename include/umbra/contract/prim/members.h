// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Member lists: each struct of a change set names its members once, for all the
// code that has to visit every one of them. This file owns what a member list
// is.
//
// The problem. Some code does the same with every member of a prim, whatever
// the member is. An example is the digest, one number computed from all the
// values of a prim, by which two scenes are compared
// (src/device/validation/check_digest.h). C++23 has no way to go through the
// members of a struct, so such code would name them one by one. Someone then
// adds a member to the struct, and forgets the digest. Everything compiles, and
// two scenes that differ in that member alone count as equal.
//
// The solution. Each struct has a list of its members right beside it. A walk,
// the code that visits every member, reads the list and names no member itself.
// So a new member goes into the list, and reaches every walk.
//
// What a list is. It is a function Members that takes a value of the struct,
// and returns references to its members as a tuple, in the order they are
// declared. For a texture:
//
//   struct Texture {               auto Members(const Texture& texture) {
//     TextureId id;                  const auto& [id, file, color_space] =
//     std::string_view file;             texture;
//     std::string_view color_space;  return std::tie(id, file, color_space);
//   };                             }
//
// ForEachMember calls a function with each element of that tuple: first the id,
// then the file, then the color space. A member may be a struct with a list of
// its own, so a walk can go down into it.
//
// What if someone forgets the list? Two checks stop the build:
//
// 1. The new member is not in the brackets. The line with the brackets is a
//    structured binding, which has to name exactly as many members as the
//    struct has. A fourth member in Texture makes the three names an error.
// 2. The new member is in the brackets, and not in std::tie. The walk would
//    skip it. ForEachMember requires ListsEveryMember, which tries to build the
//    struct from the listed members and one value more:
//
//      tuple                          Texture{...} with one value more
//      id, file, color_space          4 values for 3 members: does not compile
//      id, file                       3 values for 3 members: compiles
//
//    When it compiles, the extra value filled a member that the list leaves
//    out.
//
// Neither check looks at the names. The names in the brackets stand for the
// members by position, so they have to be in the order of the declaration.
//
// Where the lists are. Each lies beside its struct, in this module and in
// include/umbra/base/colorimetry/color.h. The code that copies the prims into
// the memory of a device does not use them (src/device/cpu/copies.h,
// src/device/gpu/backend/held.h). It does something else with each member, so
// it names them.

#pragma once

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// A struct with a member list: a call Members(value) compiles.
template <typename T>
concept HasMembers = requires(const T& value) { Members(value); };

// The tuple of references Members gives for a T.
template <HasMembers T>
using MemberTuple = decltype(Members(std::declval<const T&>()));

// The number of members a T lists.
template <HasMembers T>
inline constexpr std::size_t kMemberCount = std::tuple_size_v<MemberTuple<T>>;

// The type of the member of T at `index` in its list, without the reference.
template <HasMembers T, std::size_t index>
using MemberType =
    std::remove_cvref_t<std::tuple_element_t<index, MemberTuple<T>>>;

namespace members_internal {

// A value that converts to any type: the one value more that ListsEveryMember
// tries to build a struct with. The conversion has no body. The compiler only
// asks whether the code would compile, and never runs it.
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

// Whether a T can be built from its listed members, at the positions `kIndex`,
// plus one more value. True means that the list leaves a member out.
template <typename T, std::size_t... kIndex>
constexpr bool CanTakeOneMore(std::index_sequence<kIndex...> /*indices*/) {
  return requires { T{std::declval<MemberType<T, kIndex>>()..., AnyValue()}; };
}

}  // namespace members_internal

// A struct whose list leaves no member out: built from the listed members, it
// has no room for one value more.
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
