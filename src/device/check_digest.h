// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The digest of a prim: a 64-bit FNV-1a hash of its members, walked
// through their member lists, each id hashed as its place among the ids
// met.
//
// A prim is digested member by member, through the member lists of its
// structs (include/umbra/device/members.h), each member by its type alone:
// no member is named here, so a member added to a prim reaches the digest
// as soon as its list has it. An id met on the way, the prim's own or one
// it refers to, is hashed as its place among the ids met, and kept.

#pragma once

#include <Imath/ImathMatrix.h>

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

#include "umbra/core/safety.h"
#include "umbra/core/wrapping.h"
#include "umbra/device/members.h"
#include "umbra/device/render_data.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::internal {

// A 64-bit FNV-1a hash.
using Digest = std::uint64_t;

// A 64-bit FNV-1a hash of what it is given, in order. FNV-1a hashes one byte
// at a time, h ← (h ⊕ byte) · p mod 2⁶⁴, from an offset basis; it is fast,
// and spreads a change of one byte over the whole digest, which is all a
// digest compared for equality needs. It is not cryptographic. Each
// variable-length part is hashed with its length first, so that two
// sequences of parts cannot run into each other and hash alike.
class Hasher {
 public:
  // Hashes the number of `values`, then their bytes: those of a type with
  // no padding.
  template <typename T>
  void Span(std::span<const T> values) {
    static_assert(std::is_trivially_copyable_v<T>);
    Value(values.size());
    Raw(std::as_bytes(values));
  }

  // Hashes the bytes of `value`, of a type with no padding: padding bytes
  // hold anything, and would make equal values hash apart.
  template <typename T>
  void Value(const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    Raw(std::as_bytes(std::span<const T, 1>(&value, 1)));
  }

  // Hashes the elements of `matrix`, row by row.
  void Value(const Imath::M44d& matrix) {
    Value(math::imath::RowMajor<double>(matrix));
  }

  // Hashes the length of `text`, then its characters.
  void Text(std::string_view text) {
    Span(std::span<const char>(text.data(), text.size()));
  }

  // The hash of everything given so far; giving more continues it.
  [[nodiscard]] Digest digest() const { return digest_; }

 private:
  // FNV's 64-bit offset basis: the hash of nothing.
  static constexpr Digest kOffset = 14695981039346656037ULL;
  // FNV's 64-bit prime, 2⁴⁰ + 2⁸ + 0xb3.
  static constexpr Digest kPrime = 1099511628211ULL;

  // Hashes `bytes`, one at a time: xor it in, then multiply by kPrime,
  // wrapping modulo 2⁶⁴.
  void Raw(std::span<const std::byte> bytes) {
    for (const std::byte byte : bytes) {
      digest_ = core::WrappingMul(digest_ ^ static_cast<Digest>(byte), kPrime);
    }
  }

  // The hash so far.
  Digest digest_ = kOffset;
};

// An id met in a value digested: the id of the prim the value belongs to,
// or of a prim it refers to.
using Reference =
    std::variant<PrototypeId, LightId, MaterialId, CameraId, TextureId>;

// What the check keeps of a value: its digest, each id in it hashed as its
// place in `references`, and those ids, which the state's digest resolves
// to the keys of the prims they name whatever their ids (see StateDigest).
struct Digested {
  // The digest of the value, its ids as their places in `references`.
  Digest digest = 0;
  // The ids met, in the order the digest met them.
  std::vector<Reference> references;
};

// Digests a value of the change set, member by member through the member
// lists of its structs, each member by its type alone: a number or an enum
// as its bytes, an id as its place among the ids met, a string, an array,
// an optional and a variant with their count, presence or index first, a
// fixed array element by element, a matrix row by row, and a struct
// member by member. The counts, presences and indices keep two values from
// running into each other and hashing alike.
class Digester {
 public:
  // A number, a boolean or an enum, as its bytes.
  template <typename T>
    requires(std::is_arithmetic_v<T> || (std::is_enum_v<T> && !PrimId<T>))
  void Hash(T value) {
    hasher_.Value(value);
  }

  // An id, as its place among the ids met, which keeps it.
  template <PrimId T>
  void Hash(T prim) {
    hasher_.Value(references_.size());
    references_.emplace_back(prim);
  }

  // A string: its length, then its characters.
  void Hash(std::string_view text) { hasher_.Text(text); }

  // An array: its count, then its elements; numbers as their bytes.
  template <typename T>
  void Hash(std::span<const T> items) {
    if constexpr (std::is_arithmetic_v<T> ||
                  (std::is_enum_v<T> && !PrimId<T>)) {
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

  // A variant: the index of its alternative, then the value, so that values
  // of two types with the same bytes hash apart.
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

  // A matrix, row by row: a dome light's orientation, from a frame that is
  // none of umbra::math's spaces (include/umbra/device/light.h).
  void Hash(const Imath::M44d& matrix) { hasher_.Value(matrix); }

  // A transform, as its matrix, row by row.
  template <typename From, typename To>
  void Hash(const math::Transformd<From, To>& transform) {
    hasher_.Value(math::RowMajor<double>(transform));
  }

  // A point: its x, y and z.
  template <typename Space>
  void Hash(const math::Pointf<Space>& point) {
    hasher_.Value(point.x());
    hasher_.Value(point.y());
    hasher_.Value(point.z());
  }

  // A struct, member by member in the order of its member list.
  template <HasMembers T>
  void Hash(const T& value) {
    ForEachMember(value, [this](const auto& member) { this->Hash(member); });
  }

  // What it digested, and the ids it met; it is left empty.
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

}  // namespace umbra::device::internal

UMBRA_ASSUME_NONNULL_END
