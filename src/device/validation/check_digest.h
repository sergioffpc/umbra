// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A digest: one number that stands for all the values of a prim. This file owns
// what a digest of a prim is, and how it is computed.
//
// The problem. The change set check has to say whether two renders hold the
// same scene. Comparing them value by value would mean keeping every value, and
// a mesh may have millions of points. So the check turns the values of each
// prim into one number of 64 bits, the digest, and keeps that instead. Equal
// values always give equal digests. Different values almost always give
// different ones.
//
// How a digest is computed. A computer holds every value as bytes, and a byte
// is a number from 0 to 255. The digest starts at a fixed number. Then it takes
// one byte at a time, and does two things with it:
//
// 1. It mixes the byte into the lowest 8 bits of the digest, with an exclusive
//    or. That flips each bit of the digest where the byte has a 1.
// 2. It multiplies the digest by a large fixed number, and keeps the lowest 64
//    bits of the product. That spreads the byte over the higher bits
//    (include/umbra/base/quantity/wrapping.h).
//
// Every later byte multiplies the digest again. So the digest depends on every
// byte and on their order:
//
//   bytes    digest, in hexadecimal
//   "ab"     089c4407b545986a
//   "ba"     08a63307b54dd00c
//
// This way of computing a digest is called FNV-1a. It is short and fast. It
// does not stop a person who looks for two different values with one digest on
// purpose, but here nobody does. With h the digest so far, p the large fixed
// number, and ⊕ the exclusive or, each byte gives
//
//   h ← (h ⊕ byte) · p mod 2⁶⁴
//
// Lengths come first. The texts "ab" and "c" have the same bytes, one after the
// other, as the texts "a" and "bc". Their digests would be equal. So the digest
// takes the length of each text, and of each array, before its bytes: 2, "ab",
// 1, "c" in the first case, and 1, "a", 2, "bc" in the second.
//
// Member by member. The digest does not take the bytes of a whole struct. A
// struct may hold unused bytes between its members, which hold anything. It
// also holds the address of each array, and not the array. So the digest walks
// the members one by one, and the type of a member says how to take it. The
// walk reads the list of members that each struct gives
// (include/umbra/contract/prim/members.h). So this file names no member, and a
// member added to a prim's list reaches the digest by itself.
//
// Ids. The ids of the prims may differ between two renders of one scene, so the
// digest must not take them. In place of each id, it takes how many ids it met
// before. It keeps the ids themselves in a list, beside the digest. For
// example, a material has the id 2 and reads the textures 4 and 9. In another
// render, it has the id 5 and reads the textures 1 and 0:
//
//                     ids met    the digest takes
//   one render        2, 4, 9    0, 1, 2
//   another render    5, 1, 0    0, 1, 2
//
// Both give the same digest. Whether the textures are the same ones is a
// question that the list answers, once each id is turned into the name of its
// prim (src/device/validation/check_state.h).
//
// Source:
// - Glenn Fowler, Landon Curt Noll and Phong Vo, "FNV Hash",
//   http://www.isthe.com/chongo/tech/comp/fnv/; the FNV-1a hash and its 64-bit
//   parameters.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/wrapping.h"
#include "umbra/contract/prim/members.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation::internal {

// A digest: 64 bits, as FNV-1a computes them.
using Digest = std::uint64_t;

// Computes the FNV-1a digest of the bytes it is given, in the order it is given
// them. See the top of this file. To hash a value is to take its bytes into the
// digest.
class Hasher {
 public:
  // Hashes the number of `values`, then their bytes. `T` has no padding, the
  // unused bytes that a type may hold.
  template <typename T>
  void Span(std::span<const T> values) {
    static_assert(std::is_trivially_copyable_v<T>);
    Value(values.size());
    Raw(std::as_bytes(values));
  }

  // Hashes the bytes of `value`, of a type with no padding. Padding bytes
  // hold anything, and would make equal values hash apart.
  template <typename T>
  void Value(const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    Raw(std::as_bytes(std::span<const T, 1>(&value, 1)));
  }

  // Hashes the length of `text`, then its characters.
  void Text(std::string_view text) {
    Span(std::span<const char>(text.data(), text.size()));
  }

  // The digest of everything given so far. Giving more continues it.
  [[nodiscard]] Digest digest() const { return digest_; }

 private:
  // The number that the digest starts at, FNV's 64-bit offset basis. It is the
  // digest of no bytes.
  static constexpr Digest kOffset = 14695981039346656037ULL;
  // The number that each step multiplies by, FNV's 64-bit prime:
  // 2⁴⁰ + 2⁸ + 0xb3.
  static constexpr Digest kPrime = 1099511628211ULL;

  // Hashes `bytes`, one at a time, by the two steps at the top of this file.
  void Raw(std::span<const std::byte> bytes) {
    for (const std::byte byte : bytes) {
      digest_ = base::quantity::WrappingMul(digest_ ^ static_cast<Digest>(byte),
                                            kPrime);
    }
  }

  // The digest so far.
  Digest digest_ = kOffset;
};

// An id that a digest met: the id of the prim itself, or of a prim that it
// refers to.
using Reference =
    std::variant<contract::prim::PrototypeId, contract::prim::LightId,
                 contract::prim::MaterialId, contract::prim::CameraId,
                 contract::prim::TextureId>;

// What the check keeps of a value: its digest, and the ids that the digest left
// out. StateDigest turns those ids into the names of their prims
// (src/device/validation/check_state.h).
struct Digested {
  // The digest of the value. It takes each id as its place in `references`.
  Digest digest = 0;
  // The ids met, in the order the digest met them.
  std::vector<Reference> references;
};

// Computes the digest of a prim, or of a member of one. The type of each value
// says how it is hashed:
//
// - a number, a quantity, a count, an index or an enum, as its bytes;
// - an id, as its place among the ids met;
// - a string or an array, with its length first;
// - an optional value, with whether it is there first;
// - a variant, with the index of the type it holds first;
// - a fixed array, element by element;
// - a matrix, row by row;
// - a struct, member by member.
//
// What comes first keeps two different values from giving the same bytes.
class Digester {
 public:
  // A number, a boolean or an enum, as its bytes.
  template <typename T>
    requires(std::is_arithmetic_v<T> ||
             (std::is_enum_v<T> && !contract::prim::PrimId<T>))
  void Hash(T value) {
    hasher_.Value(value);
  }

  // A quantity, as its number. A member's type fixes the unit, so the unit
  // tells no two values apart.
  template <base::quantity::Unit U, typename Rep>
  void Hash(base::quantity::Quantity<U, Rep> quantity) {
    Hash(quantity.Value());
  }

  // A count, as its number.
  template <base::quantity::Numbered Tag>
  void Hash(base::quantity::Count<Tag> count) {
    Hash(count.Value());
  }

  // An index, as its number.
  template <base::quantity::Numbered Tag>
  void Hash(base::quantity::Index<Tag> index) {
    Hash(index.Value());
  }

  // An id, as the number of ids met before it. The digester keeps the id.
  template <contract::prim::PrimId T>
  void Hash(T prim) {
    hasher_.Value(references_.size());
    references_.emplace_back(prim);
  }

  // A string: its length, then its characters.
  void Hash(std::string_view text) { hasher_.Text(text); }

  // An array: its count, then its elements. Numbers are hashed as their
  // bytes.
  template <typename T>
  void Hash(std::span<const T> items) {
    if constexpr (std::is_arithmetic_v<T> ||
                  (std::is_enum_v<T> && !contract::prim::PrimId<T>)) {
      hasher_.Span(items);
    } else {
      hasher_.Value(items.size());
      for (const T& item : items) {
        Hash(item);
      }
    }
  }

  // An optional value: whether it is there, then the value.
  template <typename T>
  void Hash(const std::optional<T>& value) {
    hasher_.Value(value.has_value());
    if (value.has_value()) {
      Hash(*value);
    }
  }

  // A variant: the index of the type it holds, then the value. So a sphere of
  // radius 1 and a disk of radius 1 hash apart.
  template <typename... T>
  void Hash(const std::variant<T...>& value) {
    hasher_.Value(value.index());
    std::visit([this](const auto& held) { this->Hash(held); }, value);
  }

  // A fixed array, element by element. Its type fixes its length.
  template <typename T, std::size_t N>
  void Hash(const std::array<T, N>& values) {
    for (const T& value : values) {
      Hash(value);
    }
  }

  // A transform, as its matrix, row by row.
  template <typename From, typename To>
  void Hash(const base::math::Transformd<From, To>& transform) {
    hasher_.Value(base::math::RowMajor<double>(transform));
  }

  // A point: its x, y and z.
  template <typename Space>
  void Hash(const base::math::Pointf<Space>& point) {
    hasher_.Value(point.x());
    hasher_.Value(point.y());
    hasher_.Value(point.z());
  }

  // A struct, member by member in the order of its member list.
  template <contract::prim::HasMembers T>
  void Hash(const T& value) {
    contract::prim::ForEachMember(
        value, [this](const auto& member) { this->Hash(member); });
  }

  // The digest of all that was hashed, and the ids met. The ids are moved out,
  // and the digest is not reset, so Take is called once.
  [[nodiscard]] Digested Take() {
    return {.digest = hasher_.digest(), .references = std::move(references_)};
  }

 private:
  // The digest so far.
  Hasher hasher_;
  // The ids met so far.
  std::vector<Reference> references_;
};

// The digest of `value`, a prim or a member of one, with the ids met in it.
template <typename T>
Digested DigestOf(const T& value) {
  Digester digester;
  digester.Hash(value);
  return digester.Take();
}

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
