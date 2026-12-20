// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A CPU device's own copies of the prims a change set gives. They are views
// of the same types as the change set's. They point into memory the device
// owns. The thread that copies them allocates that memory, on the device's
// NUMA node.
//
// The change set's views point into the render delegate's host copies. They
// are valid only during the commit
// (docs/adr/0013-devices-render-from-their-own-memory.md). A device that
// renders from its own memory copies what it keeps. Its BVHs read these
// copies in place (see src/device/cpu/trace.h).
//
// The copy of a prototype is split by the groups of members an update
// replaces. So an update of its points copies only its points. See
// include/umbra/contract/prim/change_set.h for the change flags.
//
// The copies are the one place a CPU device allocates through an arena of
// its own. This ADR says why, and why nowhere else:
// docs/adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md

#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Memory that holds copies of arrays: a monotonic arena. It allocates
// chunks, hands out arrays from them, and frees them all at once.
//
// - Each array stays where it is until the storage is cleared or destroyed.
//   So the views into it stay valid.
// - Each array starts at a multiple of kBufferAlignment.
// - A group of members that an update replaces together has a storage of
//   its own (see PrototypeCopy). Its small arrays share a chunk. So a commit
//   of many small prims makes about one allocation per group, not one per
//   array.
//
// src/device/cpu/copies.cc says how the storage lays the arrays out.
class UMBRA_OWNER Storage {
 public:
  Storage() = default;
  Storage(const Storage&) = delete;
  Storage& operator=(const Storage&) = delete;
  // The chunks move with their arrays, which stay where they are. The
  // storage moved from holds nothing, as a vector moved from is empty.
  Storage(Storage&& other) noexcept
      : chunks_(std::move(other.chunks_)),
        open_(std::exchange(other.open_, {})),
        open_size_(std::exchange(other.open_size_, 0)),
        bytes_(std::exchange(other.bytes_, {})) {}
  Storage& operator=(Storage&& other) noexcept {
    if (this != &other) {
      chunks_ = std::move(other.chunks_);
      open_ = std::exchange(other.open_, {});
      open_size_ = std::exchange(other.open_size_, 0);
      bytes_ = std::exchange(other.bytes_, {});
    }
    return *this;
  }
  ~Storage() = default;

  // Returns a copy of `values`, valid until Clear. The copy is empty, with no
  // allocation, when `values` is.
  template <typename T>
  [[nodiscard]] std::span<const T> Keep(std::span<const T> values)
      UMBRA_LIFETIMEBOUND {
    if (values.empty()) {
      return {};
    }
    // The values are copied into the bytes as they are, with no value
    // written first. A trivial copy constructor copies an object's bytes. So
    // such elements are copied as the array's bytes, at once.
    const std::span<T> copy = Array<T>(values.size());
    if constexpr (std::is_trivially_copy_constructible_v<T>) {
      std::ranges::copy(std::as_bytes(values),
                        std::as_writable_bytes(copy).begin());
    } else {
      std::ranges::uninitialized_copy(values, copy);
    }
    return copy;
  }

  // Returns a copy of `text`, valid until Clear. It is empty when `text`
  // is.
  [[nodiscard]] std::string_view Keep(std::string_view text)
      UMBRA_LIFETIMEBOUND;

  // Returns the copy `copy_one` makes of each of `values`, in an array valid
  // until Clear. The array is empty, with no allocation, when `values` is.
  // `copy_one` may keep in this storage the arrays its copy points to.
  template <typename From, typename CopyOne,
            typename T = std::invoke_result_t<const CopyOne&, const From&>>
  [[nodiscard]] std::span<const T> KeepEach(std::span<const From> values,
                                            const CopyOne& copy_one)
      UMBRA_LIFETIMEBOUND {
    if (values.empty()) {
      return {};
    }
    const std::span<T> copies = Array<T>(values.size());
    auto out = copies.begin();
    for (const From& value : values) {
      std::construct_at(std::to_address(out), copy_one(value));
      ++out;
    }
    return copies;
  }

  // Frees every chunk. Every view into the storage dangles after it.
  void Clear();

  // Returns the bytes of the chunks the storage holds, as allocated. The
  // room left in the open chunk counts too.
  [[nodiscard]] base::quantity::Bytes bytes() const { return bytes_; }

 private:
  // A chunk's bytes, and their owner. No value is written to the bytes
  // before an array is copied in.
  // NOLINTBEGIN(cppcoreguidelines-avoid-c-arrays): owns raw bytes.
  // NOLINTBEGIN(modernize-avoid-c-arrays): owns raw bytes.
  using ChunkBytes = std::byte[];
  // NOLINTEND(modernize-avoid-c-arrays)
  // NOLINTEND(cppcoreguidelines-avoid-c-arrays)
  using Chunk = std::unique_ptr<ChunkBytes>;

  // The bytes of the first chunk the storage opens, and of the largest. The
  // first holds the arrays of a small prim. The largest bounds the room a
  // storage leaves unused.
  static constexpr std::size_t kFirstChunk = 256;
  static constexpr std::size_t kLargestChunk =
      (64U * base::quantity::kKiB).Value();

  // Returns the bytes of an array of `count` elements of T, with no element
  // made yet. `count` is above 0. T is trivially destructible, since Clear
  // frees the chunks without destroying what they hold.
  template <typename T>
  [[nodiscard]] std::span<T> Array(std::size_t count) {
    static_assert(std::is_trivially_destructible_v<T>);
    static_assert(alignof(T) <= contract::prim::kBufferAlignment);
    const std::span<std::byte> bytes = Bytes(count * sizeof(T));
    // SAFETY: Bytes gives count * sizeof(T) bytes that no other array
    // holds, at a multiple of kBufferAlignment, which alignof(T) divides.
    UMBRA_UNSAFE_BUFFER_BEGIN
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): see above.
    return {reinterpret_cast<T*>(bytes.data()), count};
    UMBRA_UNSAFE_BUFFER_END
  }

  // Returns a new chunk of `size` bytes, kept until Clear.
  std::span<std::byte> NewChunk(std::size_t size);

  // Returns `size` bytes at a multiple of kBufferAlignment. They come from
  // the open chunk, a new open chunk, or a chunk of their own.
  std::span<std::byte> Bytes(std::size_t size);

  // Every chunk the storage allocated.
  std::vector<Chunk> chunks_;
  // The bytes of the open chunk no array holds yet.
  std::span<std::byte> open_;
  // The bytes of the open chunk. It is 0 before the storage opens one.
  std::size_t open_size_ = 0;
  // See bytes().
  base::quantity::Bytes bytes_{0};
};

// A prototype, copied, with the storage of each group of members an update
// replaces together.
struct PrototypeCopy {
  // The prototype. Its spans point into the storages below.
  contract::prim::Prototype view;
  // The prototype's path.
  Storage path;
  // kPlacement: its instances.
  Storage placement;
  // kPoints: its points.
  Storage points;
  // kTopology: its triangles, source faces and face vertex counts.
  Storage topology;
  // kPrimvars: its normals and primvars.
  Storage primvars;
  // kMaterials: its materials and the material of each triangle.
  Storage materials;
  // kEmission: its emission. The view holds it, so it needs no storage.
};

// A light, a camera, a material network or a texture, copied whole.
template <typename View>
struct Copy {
  // The prim. Its spans point into `storage`.
  View view;
  // Everything `view` points to.
  Storage storage;
};

// Returns the bytes the storages of `copy` hold.
[[nodiscard]] base::quantity::Bytes BytesOf(const PrototypeCopy& copy);

// Copies `prototype` into `copy`, every member. Returns the bytes it
// copied.
base::quantity::Bytes CopyPrototype(const contract::prim::Prototype& prototype,
                                    PrototypeCopy& copy);

// Applies `updated` to `copy`. It copies the members the flags name, and
// keeps the others. Returns the bytes it copied.
base::quantity::Bytes UpdatePrototype(
    const contract::prim::UpdatedPrototype& updated, PrototypeCopy& copy);

// Return copies of a light, a camera, a material network and a texture. The
// arrays and strings they point to are copied into `storage`. `storage` must
// outlive the copy.
[[nodiscard]] contract::prim::Light CopyOf(
    const contract::prim::Light& light, Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] contract::prim::Camera CopyOf(
    const contract::prim::Camera& camera, Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] contract::prim::MaterialNetwork CopyOf(
    const contract::prim::MaterialNetwork& material,
    Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] contract::prim::Texture CopyOf(
    const contract::prim::Texture& texture,
    Storage& storage UMBRA_LIFETIMEBOUND);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
