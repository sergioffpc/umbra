// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the payload of a message of a distributed render is written and read:
// a sequence of fields, each a little-endian number, a string, or an array,
// with no padding and no alignment, in the order the writer puts them and
// the reader takes them (src/remote/messages.h lays out each message).
// Every number is copied as it lies in memory, little-endian on every host
// umbra builds for (include/umbra/cluster/frame.h), so neither end swaps
// bytes.
//
// A string is its length in bytes, a 64-bit count, then its bytes; an
// array is its count of elements, then their bytes, one after another. A
// reader checks every count against the bytes left before it allocates, so
// a payload that is cut short or lies about a count fails its read instead
// of making it allocate what the payload cannot hold.
//
// A change set or a film is gigabytes of arrays that already lie in memory.
// The writer copies only the small fields, into chunks of its own, and
// views each large array where it lies, so a message is a list of parts
// that a connection sends one after another without copying them together
// (include/umbra/cluster/connection.h, SendParts).

#ifndef UMBRA_REMOTE_WIRE_H_
#define UMBRA_REMOTE_WIRE_H_

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote::internal {

static_assert(std::endian::native == std::endian::little);

// The payload of a message as it is written: parts to send one after
// another. Its parts view the arrays it was given, which must outlive the
// send.
class WireWriter {
 public:
  // Writes `value`, a number, an enum or a struct of numbers with no
  // padding, as its bytes.
  template <typename T>
    requires std::is_trivially_copyable_v<T>
  void Put(const T& value) {
    Copy(std::as_bytes(std::span(&value, 1)));
  }

  // Writes `text`: its length, then its bytes.
  void PutString(std::string_view text) {
    Put<std::uint64_t>(text.size());
    Copy(std::as_bytes(std::span(text)));
  }

  // Writes `items`: their count, then their bytes, viewed in place when
  // they are many. Their type must have no padding the bytes would carry
  // unset: numbers, and structs and arrays of numbers that fill them.
  template <typename T>
  void PutArray(std::span<const T> items UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    Put<std::uint64_t>(items.size());
    View(std::as_bytes(items));
  }

  // Writes `bytes` as they are, with no count, viewed in place when they
  // are many: the elements of an array whose count was written apart.
  void PutBytes(
      std::span<const std::byte> bytes UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    View(bytes);
  }

  // The payload's parts, in order; the writer takes nothing more after it.
  [[nodiscard]] std::span<const std::span<const std::byte>> parts()
      UMBRA_LIFETIMEBOUND {
    Close();
    return parts_;
  }

  // The bytes written so far.
  [[nodiscard]] std::uint64_t size() const { return size_; }

 private:
  // The fewest bytes an array has to be viewed in place rather than
  // copied: below it, a part of its own costs more than the copy.
  static constexpr std::size_t kViewedBytes = 4096;

  // Appends `bytes` to the chunk being written.
  void Copy(std::span<const std::byte> bytes) {
    chunk_.insert(chunk_.end(), bytes.begin(), bytes.end());
    size_ += bytes.size();
  }

  // Appends `bytes` as a part of its own when they are many, after the
  // chunk written so far; copies them into it otherwise.
  void View(std::span<const std::byte> bytes) {
    if (bytes.size() < kViewedBytes) {
      Copy(bytes);
      return;
    }
    Close();
    parts_.push_back(bytes);
    size_ += bytes.size();
  }

  // Ends the chunk being written, as a part, when it holds anything.
  void Close() {
    if (chunk_.empty()) {
      return;
    }
    // A deque keeps its elements in place as it grows, and a moved vector
    // keeps its storage, so the part stays valid.
    chunks_.push_back(std::move(chunk_));
    chunk_.clear();
    parts_.emplace_back(chunks_.back());
  }

  // The chunks closed so far, which parts_ view.
  std::deque<std::vector<std::byte>> chunks_;
  // The chunk being written.
  std::vector<std::byte> chunk_;
  // The parts, chunks and arrays viewed in place, in order.
  std::vector<std::span<const std::byte>> parts_;
  // See size().
  std::uint64_t size_ = 0;
};

// The fields of a payload as they are read, in the order they were
// written. A read past the end, or a count the bytes left cannot hold,
// fails the reader: it then reads zeros and empties, and HasFailed says so,
// so that a decoder checks once, at its end.
class WireReader {
 public:
  // A reader of `bytes`, which outlive it.
  explicit WireReader(
      std::span<const std::byte> bytes UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : rest_(bytes) {}

  // The next value of type T, as Put wrote it; T() once failed.
  template <typename T>
    requires std::is_trivially_copyable_v<T> &&
             std::is_default_constructible_v<T>
  [[nodiscard]] T Get() {
    const std::span<const std::byte> bytes = Take(sizeof(T));
    if (bytes.size() != sizeof(T)) {
      return T();
    }
    std::array<std::byte, sizeof(T)> raw{};
    std::ranges::copy(bytes, raw.begin());
    return std::bit_cast<T>(raw);
  }

  // The next enum of type E, which fails the reader when its value lies
  // above `last`, its last enumerator.
  template <typename E>
    requires std::is_enum_v<E>
  [[nodiscard]] E GetEnum(E last) {
    const E value = Get<E>();
    if (static_cast<std::underlying_type_t<E>>(value) >
        static_cast<std::underlying_type_t<E>>(last)) {
      Fail();
      return E();
    }
    return value;
  }

  // The next string, as PutString wrote it.
  [[nodiscard]] std::string GetString() {
    const auto length = Get<std::uint64_t>();
    const std::span<const std::byte> bytes = Take(length);
    std::string text(bytes.size(), '\0');
    std::ranges::copy(bytes, std::as_writable_bytes(std::span(text)).begin());
    return text;
  }

  // The next array of T, as PutArray wrote it.
  template <typename T>
    requires std::is_trivially_copyable_v<T> &&
             std::is_default_constructible_v<T>
  [[nodiscard]] std::vector<T> GetArray() {
    return GetElements<T>(Get<std::uint64_t>());
  }

  // The next `count` elements of T, written by PutBytes with their count
  // apart.
  template <typename T>
    requires std::is_trivially_copyable_v<T> &&
             std::is_default_constructible_v<T>
  [[nodiscard]] std::vector<T> GetElements(std::uint64_t count) {
    if (count > rest_.size() / sizeof(T)) {
      Fail();
      return {};
    }
    std::vector<T> items(static_cast<std::size_t>(count));
    std::ranges::copy(Take(count * sizeof(T)),
                      std::as_writable_bytes(std::span(items)).begin());
    return items;
  }

  // The next count of items each written as at least `least_bytes` bytes,
  // which fails the reader when the bytes left cannot hold them.
  [[nodiscard]] std::uint64_t GetCount(std::uint64_t least_bytes) {
    const auto count = Get<std::uint64_t>();
    if (count > rest_.size() / std::max<std::uint64_t>(least_bytes, 1)) {
      Fail();
      return 0;
    }
    return count;
  }

  // Fails the reader, for a field whose value is no valid one.
  void Fail() {
    state_ = State::kFailed;
    rest_ = {};
  }

  // Whether a read failed.
  [[nodiscard]] bool HasFailed() const { return state_ == State::kFailed; }

  // The bytes not read yet; empty once failed.
  [[nodiscard]] std::span<const std::byte> rest() const UMBRA_LIFETIMEBOUND {
    return rest_;
  }

 private:
  // The next `count` bytes; empty, failing the reader, when fewer are left.
  [[nodiscard]] std::span<const std::byte> Take(std::uint64_t count) {
    if (count > rest_.size()) {
      Fail();
      return {};
    }
    const std::span<const std::byte> taken =
        rest_.first(static_cast<std::size_t>(count));
    rest_ = rest_.subspan(static_cast<std::size_t>(count));
    return taken;
  }

  // Whether every read so far succeeded.
  enum class State : std::uint8_t {
    // Every read so far found its bytes.
    kReading,
    // A read failed; every later one reads nothing.
    kFailed,
  };

  // The bytes not read yet.
  std::span<const std::byte> rest_;
  // See HasFailed.
  State state_ = State::kReading;
};

}  // namespace umbra::remote::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_WIRE_H_
