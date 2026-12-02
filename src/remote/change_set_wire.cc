// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a change set is written to and read from a payload; the layout is in
// src/remote/change_set_wire.h.
//
// 1. Writing walks the ChangeSet through the member lists of its structs
//    (include/umbra/device/members.h), member by member in their order,
//    and writes each member by its type alone: a number or an enum as its
//    bytes, a string, an array, an optional, a variant, a fixed array, a
//    matrix, or a struct, which it walks the same way. No member is named
//    here, so a member added to a struct crosses as soon as its list has
//    it, and a struct's bytes on the wire are its numbers whatever its
//    layout. Numbers go into the writer's chunks, and arrays of numbers
//    are viewed in place.
// 2. The arrays of points, triangles and matrices are viewed in place as
//    their bytes: a static_assert of each type checks that its bytes are
//    its numbers one after another with no padding, which member by member
//    writing would give, so a build whose layout differs does not compile
//    rather than send other bytes.
// 3. Reading walks the same types in the same order. Each array and string
//    is copied into an array of the result's storage, and each struct is
//    built from its members as they are read, in the order of its list,
//    then kept there too, so the views of the result point into nothing
//    else.
// 4. Read apart, each list of whole prims, those a kind adds or updates
//    whole, is read prim by prim, each into a storage of its own and the
//    change set that adds it alone, and the list is left empty. A prim is
//    told whole by its type alone: the element type of a list of prims a
//    ChangeSet's kind adds.
// 5. Every enum but an id is checked against its last enumerator, every
//    boolean against 0 and 1, and every variant's index against its
//    alternatives; a payload that fails a check, or a read, or holds bytes
//    after the change set, is refused whole.

#include "change_set_wire.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/members.h"
#include "umbra/device/render_data.h"
#include "umbra/device/transforms.h"
#include "wire.h"

namespace umbra::remote::internal {

namespace {

using device::ChangeFlags;
using device::Float3;

// The change flags, in the order of their bits on the wire: bit i of the
// byte written is kFlags[i].
constexpr std::array<ChangeFlags, 6> kFlags = {
    ChangeFlags::kPlacement, ChangeFlags::kPoints,    ChangeFlags::kTopology,
    ChangeFlags::kPrimvars,  ChangeFlags::kMaterials, ChangeFlags::kEmission,
};

// --- The arrays that cross where they lie --------------------------------

// A point: its value's x, y and z, then its padding, four floats
// (include/umbra/device/render_data.h checks Float3's side of it).
static_assert(std::is_standard_layout_v<Imath::V3f> &&
              sizeof(Imath::V3f) == 3 * sizeof(float) &&
              offsetof(Imath::V3f, x) == 0 &&
              offsetof(Imath::V3f, y) == sizeof(float) &&
              offsetof(Imath::V3f, z) == 2 * sizeof(float));
// A triangle: its corners' three indices.
static_assert(std::is_standard_layout_v<device::Triangle> &&
              sizeof(device::Triangle) == 3 * sizeof(std::uint32_t));
// A matrix: its sixteen doubles, row by row.
static_assert(std::is_standard_layout_v<Imath::M44d> &&
              sizeof(Imath::M44d) == 16 * sizeof(double) &&
              offsetof(Imath::M44d, x) == 0);

// The structs whose arrays cross where they lie, as their bytes, which the
// asserts above check are their numbers.
template <typename T>
concept InPlace =
    std::same_as<T, Float3> || std::same_as<T, device::Triangle> ||
    std::same_as<T, Imath::M44d>;

// The last enumerator of each enum of the change set that is not an id,
// which a value read must not pass; an enum without one does not read.
constexpr device::PrimvarRate LastOf(device::PrimvarRate /*type*/) {
  return device::PrimvarRate::kPerCorner;
}
constexpr device::Sidedness LastOf(device::Sidedness /*type*/) {
  return device::Sidedness::kDoubleSided;
}
constexpr device::Normalization LastOf(device::Normalization /*type*/) {
  return device::Normalization::kNormalized;
}
constexpr device::ShaderKind LastOf(device::ShaderKind /*type*/) {
  return device::ShaderKind::kOsl;
}
constexpr device::DomeTextureFormat LastOf(device::DomeTextureFormat /*type*/) {
  return device::DomeTextureFormat::kCubeMapVerticalCross;
}
constexpr device::Projection LastOf(device::Projection /*type*/) {
  return device::Projection::kOrthographic;
}

// --- Writing -------------------------------------------------------------

// Writes the members of a change set into a payload, each by its type.
class ChangeSetWriter {
 public:
  // Writes into `out`, which outlives it.
  explicit ChangeSetWriter(WireWriter& out UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : out_(&out) {}

  // A number, an id or an enum, as its bytes.
  template <WireNumber T>
  void Put(const T& value) {
    out_->Put(value);
  }

  // A boolean, as a byte, 1 for true.
  template <std::same_as<bool> T>
  void Put(T value) {
    out_->Put<std::uint8_t>(value ? 1 : 0);
  }

  // A string: its length, then its bytes.
  void Put(std::string_view text) { out_->PutString(text); }

  // An array: its count, then its elements. Numbers, and the structs that
  // cross in place, go as their bytes, viewed in place when they are many;
  // other elements one by one.
  template <typename T>
  void Put(std::span<const T> items UMBRA_LIFETIME_CAPTURE_BY_THIS) {
    if constexpr (WireNumber<T>) {
      out_->PutArray(items);
    } else if constexpr (InPlace<T>) {
      out_->Put<std::uint64_t>(items.size());
      out_->PutBytes(std::as_bytes(items));
    } else {
      out_->Put<std::uint64_t>(items.size());
      for (const T& item : items) {
        Put(item);
      }
    }
  }

  // An optional value: a byte, 1 when the value follows.
  template <typename T>
  void Put(const std::optional<T>& value) {
    Put(value.has_value());
    if (value.has_value()) {
      Put(*value);
    }
  }

  // A variant: the index of its alternative, a byte, then the value.
  template <typename... T>
  void Put(const std::variant<T...>& value) {
    out_->Put(static_cast<std::uint8_t>(value.index()));
    std::visit([this](const auto& held) { this->Put(held); }, value);
  }

  // A fixed array: its elements one after another, with no count, since
  // both ends know its size.
  template <typename T, std::size_t N>
  void Put(const std::array<T, N>& values) {
    for (const T& value : values) {
      Put(value);
    }
  }

  // A matrix: its sixteen numbers, row by row.
  void Put(const Imath::M44d& matrix) { Put(device::RowMajor<double>(matrix)); }

  // A vector: its x, y and z.
  void Put(const Imath::V3f& vector) {
    Put(vector.x);
    Put(vector.y);
    Put(vector.z);
  }

  // Change flags: a byte whose bit i is kFlags[i].
  void Put(ChangeFlags flags) {
    std::uint8_t bits = 0;
    for (std::size_t bit = 0; bit < kFlags.size(); ++bit) {
      if (HasAny(flags, kFlags.at(bit))) {
        bits = static_cast<std::uint8_t>(bits | (1U << bit));
      }
    }
    out_->Put(bits);
  }

  // A struct: its members, in the order of its member list.
  template <device::HasMembers T>
  void Put(const T& value) {
    device::ForEachMember(value,
                          [this](const auto& member) { this->Put(member); });
  }

 private:
  // The payload; never null.
  WireWriter* out_;
};

// --- Reading -------------------------------------------------------------

// Whether a Kind, a member of ChangeSet, adds prims of type T.
template <typename Kind, typename T>
concept AddsPrims = requires(Kind kind) {
  { kind.added } -> std::same_as<std::span<const T>&>;
};

// Whether some kind of a ChangeSet, at `kIndex` in its list, adds prims of
// type T.
template <typename T, std::size_t... kIndex>
constexpr bool IsAddedByAKind(std::index_sequence<kIndex...> /*indices*/) {
  return (AddsPrims<device::MemberType<device::ChangeSet, kIndex>, T> || ...);
}

// A prim a change set adds or updates whole: Prototype, Light,
// MaterialNetwork, Camera or Texture, though not an UpdatedPrototype.
template <typename T>
concept WholePrim = IsAddedByAKind<T>(
    std::make_index_sequence<device::kMemberCount<device::ChangeSet>>());

// The change set that adds `prims` alone, in the list of their kind.
template <WholePrim T>
device::ChangeSet AddingAlone(std::span<const T> prims) {
  return device::FromMembers<device::ChangeSet>([prims](auto index) {
    device::MemberType<device::ChangeSet, decltype(index)::value> kind{};
    if constexpr (AddsPrims<decltype(kind), T>) {
      kind.added = prims;
    }
    return kind;
  });
}

// Reads the members of a change set into views of a storage, each by its
// type, in the order ChangeSetWriter wrote them.
class ChangeSetReader {
 public:
  // Each prim read apart: its storage and the change set that adds it
  // alone, which views that storage.
  using Apart = std::vector<std::pair<Storage, device::ChangeSet>>;

  // Reads `payload`, keeping what it reads in `storage`, or, when `apart`
  // is given, each prim added or updated whole in `apart`; all outlive it.
  ChangeSetReader(
      std::span<const std::byte> payload UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Storage& storage UMBRA_LIFETIME_CAPTURE_BY_THIS,
      Apart* UMBRA_NULLABLE apart UMBRA_LIFETIME_CAPTURE_BY_THIS = nullptr)
      : in_(payload), storage_(&storage), apart_(apart) {}

  // The next value of type T, its arrays and strings kept in the storage.
  template <typename T>
  [[nodiscard]] T Read() {
    return Read(std::type_identity<T>());
  }

  // Whether the payload held exactly a valid change set.
  [[nodiscard]] bool HasSucceeded() const {
    return !in_.HasFailed() && in_.rest().empty();
  }

 private:
  // A number.
  template <WireNumber T>
    requires(!std::is_enum_v<T>)
  T Read(std::type_identity<T> /*type*/) {
    return in_.Get<T>();
  }

  // An id: any value names a prim, held or not, which the devices check.
  template <device::PrimId T>
  T Read(std::type_identity<T> /*type*/) {
    return in_.Get<T>();
  }

  // An enum, which fails the reader past its last enumerator.
  template <typename T>
    requires(std::is_enum_v<T> && !device::PrimId<T>)
  T Read(std::type_identity<T> /*type*/) {
    return in_.GetEnum(LastOf(T()));
  }

  // A boolean, which fails the reader on a byte above 1.
  template <std::same_as<bool> T>
  T Read(std::type_identity<T> /*type*/) {
    const auto flag = in_.Get<std::uint8_t>();
    if (flag > 1) {
      in_.Fail();
    }
    return flag == 1;
  }

  // A string, kept.
  std::string_view Read(std::type_identity<std::string_view> /*type*/) {
    return storage_->Keep(in_.GetString());
  }

  // An array, kept, or a list of whole prims read apart, when the reader
  // reads apart.
  template <typename T>
  std::span<const T> Read(std::type_identity<std::span<const T>> /*type*/) {
    if constexpr (WireNumber<T>) {
      return storage_->KeepArray(in_.GetArray<T>());
    } else if constexpr (WholePrim<T>) {
      return apart_ != nullptr ? ReadApart<T>() : ReadEach<T>();
    } else {
      return ReadEach<T>();
    }
  }

  // An array of values that are not numbers, read one by one, kept. Its
  // count is checked against the bytes left before anything is allocated:
  // each element takes at least a byte, and one of the structs that cross
  // in place its whole size.
  template <typename T>
  std::span<const T> ReadEach() {
    const std::uint64_t count = in_.GetCount(InPlace<T> ? sizeof(T) : 1);
    std::vector<T> items;
    items.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t index = 0; index < count && !in_.HasFailed(); ++index) {
      items.push_back(Read<T>());
    }
    return storage_->KeepArray(std::move(items));
  }

  // A list of whole prims, read apart: each into a storage of its own in
  // apart_, as the change set that adds it alone, leaving the list empty.
  template <WholePrim T>
  std::span<const T> ReadApart() {
    const std::uint64_t count = in_.GetCount(1);
    Storage* const whole = storage_;
    for (std::uint64_t index = 0; index < count && !in_.HasFailed(); ++index) {
      auto& [storage, alone] = apart_->emplace_back();
      storage_ = &storage;
      alone = AddingAlone(storage.KeepArray(std::vector{Read<T>()}));
    }
    storage_ = whole;
    return {};
  }

  // An optional value.
  template <typename T>
  std::optional<T> Read(std::type_identity<std::optional<T>> /*type*/) {
    if (!Read<bool>()) {
      return std::nullopt;
    }
    return Read<T>();
  }

  // A variant, which fails the reader on an index past its alternatives.
  template <typename... T>
  std::variant<T...> Read(std::type_identity<std::variant<T...>> /*type*/) {
    using Variant = std::variant<T...>;
    const auto index = in_.Get<std::uint8_t>();
    return
        [this, index]<std::size_t... kIndex>(std::index_sequence<kIndex...>) {
          static constexpr std::array kAlternatives = {
              &ChangeSetReader::ReadAlternative<Variant, kIndex>...};
          if (index >= kAlternatives.size()) {
            in_.Fail();
            return Variant();
          }
          return (this->*kAlternatives.at(index))();
        }(std::index_sequence_for<T...>());
  }

  // The alternative `kIndex` of `Variant`, read.
  template <typename Variant, std::size_t kIndex>
  Variant ReadAlternative() {
    return Variant(std::in_place_index<kIndex>,
                   Read<std::variant_alternative_t<kIndex, Variant>>());
  }

  // A fixed array, element by element.
  template <typename T, std::size_t N>
  std::array<T, N> Read(std::type_identity<std::array<T, N>> /*type*/) {
    std::array<T, N> values{};
    for (T& value : values) {
      value = Read<T>();
    }
    return values;
  }

  // A matrix, from its sixteen numbers, row by row, as Imath lays it out.
  Imath::M44d Read(std::type_identity<Imath::M44d> /*type*/) {
    const auto row = Read<std::array<double, 16>>();
    return {row.at(0),  row.at(1),  row.at(2),  row.at(3),
            row.at(4),  row.at(5),  row.at(6),  row.at(7),
            row.at(8),  row.at(9),  row.at(10), row.at(11),
            row.at(12), row.at(13), row.at(14), row.at(15)};
  }

  // A vector, from its x, y and z, read in the order they were written: the
  // elements of a braced list are evaluated in order.
  Imath::V3f Read(std::type_identity<Imath::V3f> /*type*/) {
    return Imath::V3f{Read<float>(), Read<float>(), Read<float>()};
  }

  // Change flags, which fail the reader on a bit no flag has.
  ChangeFlags Read(std::type_identity<ChangeFlags> /*type*/) {
    const auto bits = in_.Get<std::uint8_t>();
    if ((static_cast<unsigned>(bits) >> kFlags.size()) != 0U) {
      in_.Fail();
    }
    ChangeFlags flags = ChangeFlags::kNone;
    for (std::size_t bit = 0; bit < kFlags.size(); ++bit) {
      if (((static_cast<unsigned>(bits) >> bit) & 1U) != 0U) {
        flags = flags | kFlags.at(bit);
      }
    }
    return flags;
  }

  // A struct, built from its members read in the order of its member list.
  template <device::HasMembers T>
  T Read(std::type_identity<T> /*type*/) {
    return device::FromMembers<T>([this](auto index) {
      return this->Read<device::MemberType<T, decltype(index)::value>>();
    });
  }

  // The payload.
  WireReader in_;
  // Where what is read is kept; never null.
  Storage* storage_;
  // Where each prim added or updated whole is read apart, when it is.
  Apart* UMBRA_NULLABLE apart_;
};

// The error of a payload that does not read as a change set.
core::Error NotAChangeSet() {
  return {core::ErrorCode::kOutOfRange,
          "a change set from the coordinator does not read as one"};
}

}  // namespace

void WriteChangeSet(const device::ChangeSet& changes, WireWriter& out) {
  ChangeSetWriter(out).Put(changes);
}

std::expected<ReceivedChangeSet, core::Error> ReadChangeSet(
    std::span<const std::byte> payload) {
  ReceivedChangeSet received;
  ChangeSetReader reader(payload, received.storage_);
  received.view_ = reader.Read<device::ChangeSet>();
  if (!reader.HasSucceeded()) {
    return std::unexpected(NotAChangeSet());
  }
  return received;
}

std::expected<ChangeSetApart, core::Error> ReadChangeSetApart(
    std::span<const std::byte> payload) {
  ChangeSetApart read;
  ChangeSetReader::Apart apart;
  ChangeSetReader reader(payload, read.rest.storage_, &apart);
  read.rest.view_ = reader.Read<device::ChangeSet>();
  if (!reader.HasSucceeded()) {
    return std::unexpected(NotAChangeSet());
  }
  read.prims.reserve(apart.size());
  for (auto& [storage, alone] : apart) {
    ReceivedChangeSet& prim = read.prims.emplace_back();
    prim.storage_ = std::move(storage);
    prim.view_ = alone;
  }
  return read;
}

}  // namespace umbra::remote::internal
