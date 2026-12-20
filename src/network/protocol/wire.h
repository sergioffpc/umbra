// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the payload of a message of a distributed render is written and read.
// A payload is a sequence of fields with no padding and no alignment. Each
// field is a little-endian number, a string or an array. The reader takes
// the fields in the order the writer puts them.
// include/umbra/network/protocol/protocol.h lays out each message.
//
// Every number is copied as it lies in memory. Every host umbra builds for is
// little-endian (include/umbra/network/transport/frame.h). So neither end swaps
// bytes.
//
// Why fields and not structs. A coordinator node and its render nodes may be of
// different architectures, amd64 and arm64
// (docs/adr/0029-linux-arm64-is-a-native-target.md). Their compilers may lay
// one struct out differently: its padding, its alignment, the width of a
// bool. So a field is a number of fixed width or an enum, never a struct. A
// struct crosses member by member, in the order its encoder puts them. Its
// bytes on the wire then do not depend on its layout in memory.
//
// The writer and the reader take numbers and enums alone. So code that puts
// a whole struct does not compile. An array of structs may cross as its raw
// bytes only under one condition. Its encoder checks, at compile time, that
// those bytes equal what writing member by member gives. That is its numbers
// one after another, with no padding.
//
// Optionals. An optional is a byte, then the value when the byte is 1. The
// byte is 0 for an optional with no value.
//
// Durations. A duration is its nanoseconds, a signed 64-bit count, whatever
// type holds it in memory
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md). So no time
// crosses as a float of seconds, and every time has one unit on the wire.
//
// Strings and arrays. A string is its length in bytes, a 64-bit count, then
// its bytes. An array is its count of elements, then its elements one after
// another. A reader checks every count against the bytes left before it
// allocates. So a payload that is cut short, or lies about a count, fails
// its read. The payload cannot make the reader allocate more than it holds.
//
// Parts. The planes of a film chunk already lie in memory. The writer copies
// the small fields into buffers of its own. It views each large array where
// the array lies. So a message is a list of parts. A connection sends the
// parts one after another, without copying them together
// (include/umbra/network/transport/connection.h, SendParts).

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol::internal {

static_assert(std::endian::native == std::endian::little);

// A type that a field holds. It is an integer, a float or a double, each of
// one width and one meaning on every host umbra builds for. Or it is an
// enum, which crosses as its underlying integer. Three types are left out:
//
// - bool, whose width the compiler chooses. A bool crosses as a
//   std::uint8_t instead.
// - char and wchar_t, signed on amd64 and unsigned on arm64.
// - long double, whose width differs between the two.
template <typename T>
concept WireNumber =
    std::is_enum_v<T> || std::same_as<T, float> || std::same_as<T, double> ||
    (std::integral<T> && !std::same_as<T, bool> && !std::same_as<T, char> &&
     !std::same_as<T, wchar_t>);

// An index or a count (include/umbra/base/quantity/index.h). It crosses as
// its number, in the width of its tag. So a frame, a product and a pass
// each take 32 bits on the wire, as in memory.
template <typename T>
concept WireNumbered = requires(const T& value) {
  typename T::Rep;
  { value.Value() } -> std::same_as<typename T::Rep>;
  requires WireNumber<typename T::Rep>;
  requires std::constructible_from<T, typename T::Rep>;
};

// The payload of a message as it is written: parts to send one after
// another. The parts view the large arrays the writer was given. Those
// arrays must outlive the send.
class WireWriter {
 public:
  // Writes `value` as its bytes.
  template <WireNumber T>
  void Put(const T& value) {
    Copy(std::as_bytes(std::span(&value, 1)));
  }

  // Writes `value`, an index or a count, as its number.
  template <WireNumbered T>
  void Put(const T& value) {
    Put(value.Value());
  }

  // Writes `text`: its length, then its bytes.
  void PutString(std::string_view text) {
    Put<std::uint64_t>(text.size());
    Copy(std::as_bytes(std::span(text)));
  }

  // Writes `passes`, a count of passes of a product frame, in 64 bits.
  // GetPasses reads it.
  void PutPasses(base::quantity::PassCount passes) {
    Put<std::uint64_t>(passes.Value());
  }

  // Writes `batches`, a count of batches of a product frame, in 64 bits.
  // GetBatches reads it. A batch holds at least one pass, so there are no
  // more batches than passes.
  void PutBatches(base::quantity::BatchCount batches) {
    Put<std::uint64_t>(batches.Value());
  }

  // Writes `bytes` as they are, with no count. Large spans are viewed in
  // place. `bytes` is one of two things:
  //
  // - the elements of an array whose count is written apart;
  // - an array of structs whose encoder checks, at compile time, that their
  //   bytes are their members' one after another, with no padding.
  void PutBytes(
      std::span<const std::byte> bytes UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    View(bytes);
  }

  // The payload's parts, in order. The writer takes nothing more after this
  // call.
  [[nodiscard]] std::span<const std::span<const std::byte>> parts()
      UMBRA_LIFETIMEBOUND {
    Close();
    return parts_;
  }

 private:
  // The fewest bytes of an array that the writer views in place rather than
  // copies. Below it, a part of its own costs more than the copy.
  static constexpr std::size_t kViewedBytes = 4096;

  // Appends `bytes` to the chunk being written. A chunk is one of the
  // writer's own buffers.
  void Copy(std::span<const std::byte> bytes) {
    chunk_.insert(chunk_.end(), bytes.begin(), bytes.end());
  }

  // Appends `bytes` as a part of its own, after the chunk written so far,
  // when they are kViewedBytes or more. Copies them into the chunk
  // otherwise.
  void View(std::span<const std::byte> bytes) {
    if (bytes.size() < kViewedBytes) {
      Copy(bytes);
      return;
    }
    Close();
    parts_.push_back(bytes);
  }

  // Ends the chunk being written, as a part, when it holds anything.
  void Close() {
    if (chunk_.empty()) {
      return;
    }
    // A deque keeps its elements in place as it grows. A moved vector keeps
    // its storage. So the part stays valid.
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
};

// The fields of a payload as they are read, in the order they were
// written. A read past the end fails the reader. So does a count the bytes
// left cannot hold. A failed reader reads zeros and empties, and HasFailed
// says so. A decoder then checks once, at its end.
class WireReader {
 public:
  // A reader of `bytes`, which outlive it.
  explicit WireReader(
      std::span<const std::byte> bytes UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : rest_(bytes) {}

  // The next value of type T, as Put wrote it. T() once the reader failed.
  template <WireNumber T>
  [[nodiscard]] T Get() {
    const std::span<const std::byte> bytes = Take(sizeof(T));
    if (bytes.size() != sizeof(T)) {
      return T();
    }
    std::array<std::byte, sizeof(T)> raw{};
    std::ranges::copy(bytes, raw.begin());
    return std::bit_cast<T>(raw);
  }

  // The next index or count of type T, as Put wrote its number. T() once
  // the reader failed.
  template <WireNumbered T>
  [[nodiscard]] T Get() {
    return T(Get<typename T::Rep>());
  }

  // The next enum of type E. Fails the reader when the value lies above
  // `last`, the last enumerator.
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

  // The next count of items, each written as at least `least_bytes` bytes.
  // Fails the reader when the bytes left cannot hold that many items.
  [[nodiscard]] std::uint64_t GetCount(std::uint64_t least_bytes) {
    const auto count = Get<std::uint64_t>();
    if (count > rest_.size() / std::max<std::uint64_t>(least_bytes, 1)) {
      Fail();
      return 0;
    }
    return count;
  }

  // The next count of passes of a product frame, as PutPasses wrote it in
  // 64 bits. Every pass number and count of umbra has 32 bits
  // (include/umbra/contract/film/film_layout.h). So a larger count fails the
  // reader.
  [[nodiscard]] base::quantity::PassCount GetPasses() {
    return base::quantity::PassCount(GetNarrowed());
  }

  // The next count of batches of a product frame, as PutBatches wrote it in
  // 64 bits. A count that 32 bits do not hold fails the reader.
  [[nodiscard]] base::quantity::BatchCount GetBatches() {
    return base::quantity::BatchCount(GetNarrowed());
  }

  // The next 64 bits, as the 32-bit number they hold. A larger number fails
  // the reader.
  [[nodiscard]] std::uint32_t GetNarrowed() {
    const auto wide = Get<std::uint64_t>();
    if (!std::in_range<std::uint32_t>(wide)) {
      Fail();
      return 0;
    }
    return static_cast<std::uint32_t>(wide);
  }

  // Fails the reader, for a field whose value is no valid one.
  void Fail() {
    state_ = State::kFailed;
    rest_ = {};
  }

  // Whether a read failed.
  [[nodiscard]] bool HasFailed() const { return state_ == State::kFailed; }

  // The bytes not read yet; empty once the reader failed.
  [[nodiscard]] std::span<const std::byte> rest() const UMBRA_LIFETIMEBOUND {
    return rest_;
  }

 private:
  // The next `count` bytes. When fewer are left, fails the reader and
  // returns none.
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
    // A read failed. Every later read reads nothing.
    kFailed,
  };

  // The bytes not read yet.
  std::span<const std::byte> rest_;
  // See HasFailed.
  State state_ = State::kReading;
};

// An optional value of a number type: a byte, 1 when the optional holds a
// value, then the value.
template <typename T>
void PutOptional(WireWriter& out, const std::optional<T>& value) {
  out.Put<std::uint8_t>(value.has_value() ? 1 : 0);
  if (value.has_value()) {
    out.Put(*value);
  }
}

template <typename T>
std::optional<T> GetOptional(WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has > 1) {
    wire.Fail();
    return std::nullopt;
  }
  return has == 1 ? std::optional(wire.Get<T>()) : std::nullopt;
}

// A size: its bytes, as a 64-bit number.
inline void PutBytes(WireWriter& out, base::quantity::Bytes size) {
  out.Put(std::uint64_t{size.Value()});
}

// The size PutBytes wrote.
inline base::quantity::Bytes GetBytes(WireReader& wire) {
  return base::quantity::Bytes(wire.Get<std::uint64_t>());
}

// An optional size: an optional 64-bit number of bytes.
inline void PutOptionalBytes(WireWriter& out,
                             const std::optional<base::quantity::Bytes>& size) {
  PutOptional(out, size.transform([](base::quantity::Bytes held) {
    return std::uint64_t{held.Value()};
  }));
}

// The optional size PutOptionalBytes wrote.
inline std::optional<base::quantity::Bytes> GetOptionalBytes(WireReader& wire) {
  return GetOptional<std::uint64_t>(wire).transform(
      [](std::uint64_t count) { return base::quantity::Bytes(count); });
}

// The nanoseconds nearest `time`. A time past what the count holds, 292
// years, is the largest count, or the smallest below zero. NaN is 0.
[[nodiscard]] inline std::int64_t NearestNanosecondsOf(
    std::chrono::duration<double> time) {
  constexpr double kNanosecondsPerSecond = 1e9;
  // 2⁶³, the first double past the largest count.
  constexpr double kLimit = 9223372036854775808.0;
  const double nanoseconds = std::round(time.count() * kNanosecondsPerSecond);
  if (std::isnan(nanoseconds)) {
    return 0;
  }
  if (nanoseconds >= kLimit) {
    return std::numeric_limits<std::int64_t>::max();
  }
  if (nanoseconds < -kLimit) {
    return std::numeric_limits<std::int64_t>::min();
  }
  return static_cast<std::int64_t>(nanoseconds);
}

// The nanoseconds of `time`, as a duration of fractional seconds crosses.
// The count is one that reads back as `time` itself, when one lies within a
// nanosecond of the nearest. So GetSeconds reads every count written here,
// and a time read from the wire is written again as the same count.
//
// Why the nearest count is not enough. A double of seconds holds a time of
// more than 2⁵¹ ns, about 26 days, only to the nearest few nanoseconds. The
// nearest count to such a double may read back as the next double. Written
// again, it becomes another count. Below 2⁵³ ns, the count a double was read
// from lies within a nanosecond of the nearest. So the search finds it, or
// another count that reads back the same. Above 2⁵³ ns, the nearest count
// reads back.
[[nodiscard]] inline std::int64_t NanosecondsOf(
    std::chrono::duration<double> time) {
  const std::int64_t nearest = NearestNanosecondsOf(time);
  constexpr std::int64_t kLargest = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t kSmallest = std::numeric_limits<std::int64_t>::min();
  constexpr std::array<std::int64_t, 3> kSteps = {0, -1, 1};
  for (const std::int64_t step : kSteps) {
    if ((step < 0 && nearest == kSmallest) ||
        (step > 0 && nearest == kLargest)) {
      continue;
    }
    const std::chrono::nanoseconds count(nearest + step);
    if (std::chrono::duration<double>(count) == time) {
      return count.count();
    }
  }
  return nearest;
}

// Writes `time`, a duration of fractional seconds: its nanoseconds, in 64
// bits, as NanosecondsOf counts them.
inline void PutDuration(WireWriter& out, std::chrono::duration<double> time) {
  out.Put(NanosecondsOf(time));
}

// Writes `time`, a duration of whole nanoseconds: its count, in 64 bits.
inline void PutDuration(WireWriter& out, std::chrono::nanoseconds time) {
  out.Put(std::int64_t{time.count()});
}

// Reads a duration: 64 bits, its nanoseconds.
inline std::chrono::nanoseconds GetDuration(WireReader& wire) {
  return std::chrono::nanoseconds(wire.Get<std::int64_t>());
}

// Reads a duration of fractional seconds: 64 bits, its nanoseconds. Past
// 2⁵¹ ns, 26 days, neighboring counts may read as the same double. The read
// fails on every count but the one NanosecondsOf writes for that double. So
// a duration that reads crosses again as its own bytes.
inline std::chrono::duration<double> GetSeconds(WireReader& wire) {
  const auto count = wire.Get<std::int64_t>();
  const std::chrono::duration<double> time = std::chrono::nanoseconds(count);
  if (NanosecondsOf(time) != count) {
    wire.Fail();
  }
  return time;
}

// Writes an optional duration: a byte, 1 when `time` holds a duration, then
// the duration.
template <typename Duration>
void PutOptionalDuration(WireWriter& out, const std::optional<Duration>& time) {
  out.Put<std::uint8_t>(time.has_value() ? 1 : 0);
  if (time.has_value()) {
    PutDuration(out, *time);
  }
}

// Reads an optional duration, as PutOptionalDuration writes one.
inline std::optional<std::chrono::nanoseconds> GetOptionalDuration(
    WireReader& wire) {
  return GetOptional<std::int64_t>(wire).transform(
      [](std::int64_t count) { return std::chrono::nanoseconds(count); });
}

// Reads an optional duration of fractional seconds, as PutOptionalDuration
// writes one. Its duration reads as GetSeconds reads one.
inline std::optional<std::chrono::duration<double>> GetOptionalSeconds(
    WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has > 1) {
    wire.Fail();
    return std::nullopt;
  }
  return has == 1 ? std::optional(GetSeconds(wire)) : std::nullopt;
}

}  // namespace umbra::network::protocol::internal

UMBRA_ASSUME_NONNULL_END
