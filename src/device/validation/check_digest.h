// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The digest of a prim is a 64-bit FNV-1a hash of its members. The digest
// walks the members through their member lists. It hashes each id as its
// place among the ids met.
//
// A prim is digested member by member, through the member lists of its
// structs (include/umbra/contract/prim/members.h). Each member is hashed by its
// type alone. No member is named here, so a member added to a prim reaches the
// digest as soon as its list has it. An id met on the way is hashed as its
// place among the ids met, and kept. That id is the prim's own, or one the
// prim refers to.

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

// A 64-bit FNV-1a hash.
using Digest = std::uint64_t;

// A 64-bit FNV-1a hash of what it is given, in order. FNV-1a hashes one byte
// at a time, from an offset basis:
//
//   h ← (h ⊕ byte) · p mod 2⁶⁴
//
// FNV-1a is fast, and spreads a change of one byte over the whole digest.
// That is all a digest compared for equality needs. FNV-1a is not
// cryptographic. Each part of variable length is hashed with its length
// first. Two sequences of parts thus cannot run into each other and hash
// alike.
class Hasher {
 public:
  // Hashes the number of `values`, then their bytes. `T` has no padding.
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

  // The hash of everything given so far. Giving more continues the hash.
  [[nodiscard]] Digest digest() const { return digest_; }

 private:
  // FNV's 64-bit offset basis: the hash of nothing.
  static constexpr Digest kOffset = 14695981039346656037ULL;
  // FNV's 64-bit prime, 2⁴⁰ + 2⁸ + 0xb3.
  static constexpr Digest kPrime = 1099511628211ULL;

  // Hashes `bytes`, one at a time. Each byte is xored in, then the hash is
  // multiplied by kPrime, wrapping modulo 2⁶⁴.
  void Raw(std::span<const std::byte> bytes) {
    for (const std::byte byte : bytes) {
      digest_ = base::quantity::WrappingMul(digest_ ^ static_cast<Digest>(byte),
                                            kPrime);
    }
  }

  // The hash so far.
  Digest digest_ = kOffset;
};

// An id met in a value digested: the id of the prim the value belongs to,
// or of a prim it refers to.
using Reference =
    std::variant<contract::prim::PrototypeId, contract::prim::LightId,
                 contract::prim::MaterialId, contract::prim::CameraId,
                 contract::prim::TextureId>;

// What the check keeps of a value: its digest and the ids in it. The digest
// hashes each id as its place in `references`. The state's digest resolves
// those ids to the keys of the prims they name, whatever their ids (see
// StateDigest).
struct Digested {
  // The digest of the value, its ids as their places in `references`.
  Digest digest = 0;
  // The ids met, in the order the digest met them.
  std::vector<Reference> references;
};

// Digests a value of the change set, member by member through the member
// lists of its structs. Each member is hashed by its type alone:
//
// - a number, a quantity, a count, an index or an enum, as its bytes;
// - an id, as its place among the ids met;
// - a string, an array, an optional or a variant, with its count, presence
//   or index first;
// - a fixed array, element by element;
// - a matrix, row by row;
// - a struct, member by member.
//
// The counts, presences and indices keep two values from running into each
// other and hashing alike.
class Digester {
 public:
  // A number, a boolean or an enum, as its bytes.
  template <typename T>
    requires(std::is_arithmetic_v<T> ||
             (std::is_enum_v<T> && !contract::prim::PrimId<T>))
  void Hash(T value) {
    hasher_.Value(value);
  }

  // A quantity, as its number. Its unit is fixed by its member, so it is
  // always the same.
  template <base::quantity::Unit U, typename Rep>
  void Hash(base::quantity::Quantity<U, Rep> quantity) {
    Hash(quantity.Value());
  }

  // A count, as its number. Its tag is fixed by its member.
  template <base::quantity::Numbered Tag>
  void Hash(base::quantity::Count<Tag> count) {
    Hash(count.Value());
  }

  // An index, as its number. Its tag is fixed by its member.
  template <base::quantity::Numbered Tag>
  void Hash(base::quantity::Index<Tag> index) {
    Hash(index.Value());
  }

  // An id, as its place among the ids met. The digester keeps the id.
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

  // A variant: the index of its alternative, then the value. Values of two
  // types with the same bytes thus hash apart.
  template <typename... T>
  void Hash(const std::variant<T...>& value) {
    hasher_.Value(value.index());
    std::visit([this](const auto& held) { this->Hash(held); }, value);
  }

  // A fixed array, element by element.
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

  // What the digester digested, and the ids it met. The ids are moved out,
  // and the hash is not reset.
  [[nodiscard]] Digested Take() {
    return {.digest = hasher_.digest(), .references = std::move(references_)};
  }

 private:
  // The digest so far.
  Hasher hasher_;
  // The ids met so far.
  std::vector<Reference> references_;
};

// The digest of `value`, a prim or a member of one, with the ids it holds.
template <typename T>
Digested DigestOf(const T& value) {
  Digester digester;
  digester.Hash(value);
  return digester.Take();
}

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
