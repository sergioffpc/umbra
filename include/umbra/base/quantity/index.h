// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Indices and counts, whose type says what they number
// (docs/adr/0069-quantities-carry-their-unit.md, rule 3). This file owns what
// an index and a count are.
//
// The problem. umbra numbers many things. It renders the frames of an
// animation, and each frame in several passes. The number of a frame and the
// number of a pass are both plain integers. A function that takes a frame and
// then a pass also compiles when its caller writes the pass first. It then
// works on the wrong frame, and nothing says so.
//
// The solution. The type of the number names what it numbers, as a tag:
// Index<Frame> is not Index<Pass>, and the compiler refuses one for the other.
// There are two types, because such a number means one of two things:
//
// - An index is a position in a sequence: which one. The frame being rendered
//   is an index, and so is the next pass.
// - A count is how many there are: how many passes to render, or how many
//   samples a pixel holds.
//
//   frames     10   11   12   13   14   15
//              ▲                        ▲
//            first                     last
//              └───── 5 frames apart ───┘
//
// Arithmetic. The two follow different rules. Counts add: 3 passes and 4 passes
// are 7 passes. A count also takes away another one that is no larger. Two
// indices do not add: frame 10 plus frame 15 names no frame that means
// anything. But an index moves on by a count, and between two indices lies a
// count:
//
//   Index<Frame> first(10);
//   Index<Frame> last = first + Count<Frame>(5);   // frame 15
//   Count<Frame> frames = last - first;           // 5 frames
//   first + last                                  // does not compile
//
// Some numbers are only names. The number of a render node or of a network port
// is neither a position nor a count: it only says which one. That is an
// identity (include/umbra/base/identity/identity.h).
//
// Tags. A tag is an empty type that declares Rep, the integer type its numbers
// are held in. Rep is unsigned. Since the tag fixes it, a frame has the same
// width everywhere in umbra, on every machine of a render. Network messages
// keep widths of their own.
//
// Raw numbers. A raw number becomes an index or a count only where the code
// names the type, at a boundary such as a network message or a file. Value()
// reads it back. Position() gives the place of an index in an array, and is
// written inside the brackets:
//
//   // The film of this pass, in the array of the pass's films.
//   films[pass.Position()]
//
// Both types are single-source, one source that CPUs and GPUs both run
// (include/umbra/base/core/single_source.h), and are laid out in memory as
// their Rep. A person reads them as numbers
// (include/umbra/base/quantity/quantity_format.h).

#pragma once

#include <compare>
#include <cstddef>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// Is what an index or a count numbers. The tag is an empty type that
// declares Rep, the unsigned type it is counted in.
template <typename Tag>
concept Numbered =
    std::is_empty_v<Tag> && std::is_unsigned_v<typename Tag::Rep>;

// Is how many of the things `Tag` names there are. Counts of one tag add,
// subtract and compare. A default count is zero.
template <Numbered Tag>
class Count {
 public:
  // The type the count is held in, the tag's.
  using Rep = Tag::Rep;

  constexpr Count() = default;

  // Makes the count of `value` things. A raw number at a boundary becomes
  // a count here, and nowhere implicitly.
  UMBRA_HOST_DEVICE constexpr explicit Count(Rep value) : value_(value) {
    // The count is laid out as its number. A GPU reads it as the host wrote
    // it.
    static_assert(sizeof(Count) == sizeof(Rep));
    static_assert(std::is_trivially_copyable_v<Count>);
  }

  // The raw number, for a boundary to hand over.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Rep Value() const { return value_; }

  // Adds `other`, of this tag.
  UMBRA_HOST_DEVICE constexpr Count& operator+=(Count other) {
    value_ = static_cast<Rep>(value_ + other.value_);
    return *this;
  }

  // The sum of two counts of one tag.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Count operator+(Count lhs,
                                                                   Count rhs) {
    return lhs += rhs;
  }

  // Takes `other`, of this tag, away. `other` is no more than this count. A
  // count below zero is no count, and would wrap.
  UMBRA_HOST_DEVICE constexpr Count& operator-=(Count other) {
    UMBRA_EXPECTS(other.value_ <= value_,
                  "a count is taken from one no smaller");
    value_ = static_cast<Rep>(value_ - other.value_);
    return *this;
  }

  // What is left of `lhs` without `rhs`, which is no more than `lhs`.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Count operator-(Count lhs,
                                                                   Count rhs) {
    return lhs -= rhs;
  }

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Count lhs, Count rhs) = default;

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Count lhs, Count rhs) = default;

 private:
  // How many there are.
  Rep value_{};
};

// Is a position in the sequence of the things `Tag` names. Indices of one
// tag order and step. An index steps by a count, and two indices are a
// count apart. A default index is the first, zero.
template <Numbered Tag>
class Index {
 public:
  // The type the index is held in, the tag's.
  using Rep = Tag::Rep;

  constexpr Index() = default;

  // Makes the index `value`. A raw number at a boundary becomes an index
  // here, and nowhere implicitly.
  UMBRA_HOST_DEVICE constexpr explicit Index(Rep value) : value_(value) {
    // The index is laid out as its number. A GPU reads it as the host wrote
    // it.
    static_assert(sizeof(Index) == sizeof(Rep));
    static_assert(std::is_trivially_copyable_v<Index>);
  }

  // The raw number, for a boundary to hand over.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Rep Value() const { return value_; }

  // Gives the position for a subscript, in an array whose elements follow
  // the sequence from its first.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr std::size_t Position() const {
    return static_cast<std::size_t>(value_);
  }

  // Steps to the next index.
  UMBRA_HOST_DEVICE constexpr Index& operator++() {
    ++value_;
    return *this;
  }

  // Steps to the next index, and gives this one.
  UMBRA_HOST_DEVICE constexpr Index operator++(int) {
    const Index before = *this;
    ++value_;
    return before;
  }

  // Steps `count` indices ahead.
  UMBRA_HOST_DEVICE constexpr Index& operator+=(Count<Tag> count) {
    value_ = static_cast<Rep>(value_ + count.Value());
    return *this;
  }

  // The index `count` after `index`.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Index operator+(
      Index index, Count<Tag> count) {
    return index += count;
  }

  // Gives the count from `earlier` to `later`. `later` is not before
  // `earlier`. An earlier index minus a later one is no count, and would
  // wrap.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Count<Tag> operator-(
      Index later, Index earlier) {
    UMBRA_EXPECTS(earlier.value_ <= later.value_,
                  "an index is subtracted from one no earlier");
    return Count<Tag>(static_cast<Rep>(later.value_ - earlier.value_));
  }

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      Index lhs, Index rhs) = default;

  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      Index lhs, Index rhs) = default;

 private:
  // The position, from the first.
  Rep value_{};
};

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
