// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The copies that a CPU device makes of the prims it receives, in the memory of
// its NUMA node.
//
// Why copies. At a commit, the device receives views: spans that point to
// arrays of points, triangles, transforms and so on. The arrays belong to the
// render delegate, and are only valid during the commit. They may also lie on
// another NUMA node. So the device copies what it keeps, and renders from its
// copies alone (docs/adr/0013-devices-render-from-their-own-memory.md). A copy
// has the same type as the view that it copies, and its spans point into the
// device's memory. The threads that copy are those of the device's arena, so
// the copies lie on its node (src/device/cpu/arena.h). The BVHs read the points
// and the triangles where the copies hold them (src/device/cpu/bvh.h).
//
// Copying only what changed. An animated mesh has new points in every frame,
// and the same triangles in all of them. An update says which groups of a
// prototype's members changed: its points, its triangles, its materials and so
// on (ChangeFlags in include/umbra/shared/prim/change_set.h). So the copy of
// a prototype holds each group in memory of its own. The device frees and
// copies the groups that changed, and leaves the others.
//
// The arena of memory. A scene may have ten thousand small prims, each with a
// dozen small arrays. With an allocation of its own for each array, the copy
// takes about three times as long. So the arrays of a group share larger pieces
// of memory, called chunks. A Storage allocates a chunk, and hands out its
// bytes one array after another. No array is freed alone. The chunks of a group
// are freed all at once, when the group is replaced or its prim removed. Such
// an allocator is called a monotonic arena. (It is not the arena of
// src/device/cpu/arena.h, which holds threads.)
//
// For example, a storage takes an array of 100 bytes, then ones of 60, 200 and
// 4000 bytes. Each array starts at a multiple of 16 bytes, so they take 112,
// 64, 208 and 4000:
//
//   chunk 1, 256 bytes     │ 112 │ 64 │ 80 left │
//   chunk 2, 512 bytes     │ 208 │ 304 left │
//   chunk 3, 4000 bytes    │ 4000 │
//
// 1. The storage opens a chunk of 256 bytes. The first two arrays fit, and
//    leave 80 bytes.
// 2. The third does not fit in 80 bytes. The storage opens a chunk of twice the
//    size. The 80 bytes stay unused.
// 3. The fourth is larger than the next chunk would be, 1024 bytes. It gets a
//    chunk of its own, of its exact size. Chunk 2 stays open for the arrays
//    after it.
//
// Measuring. A storage made to measure lays the arrays out in chunks in the
// same way, and counts the bytes of the chunks, but allocates none and copies
// nothing. Its copies are empty. So an estimate counts the bytes that a copy
// would hold to the byte, with no memory of the copy's size
// (include/umbra/device/pipeline/memory_estimate.h).
//
// A CPU device has no other allocator of its own.
// docs/adr/0064-allocation-is-placed-by-the-thread-and-counted-by-the-device.md
// gives the measurements, and says why nowhere else.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/shared/prim/change_set.h"
#include "umbra/shared/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Memory that holds copies of arrays: a monotonic arena (see the file's
// description).
// - Each array stays where it is until the storage is cleared or destroyed, so
//   the views into it stay valid.
// - Each array starts at a multiple of kBufferAlignment.
// - An array is never freed alone. Clear frees them all.
class UMBRA_OWNER Storage {
 public:
  // What a storage does with the arrays it is given.
  enum class Mode : std::uint8_t {
    // It holds copies of them.
    kHold,
    // It counts the chunks that holding them would take, and holds nothing
    // (see the file's description).
    kMeasure,
  };

  Storage() = default;
  // A storage that does as `mode` says.
  explicit Storage(Mode mode) : mode_(mode) {}
  Storage(const Storage&) = delete;
  Storage& operator=(const Storage&) = delete;
  // The chunks move with their arrays, which stay where they are. The
  // storage moved from holds nothing, as a vector moved from is empty.
  Storage(Storage&& other) noexcept
      : chunks_(std::move(other.chunks_)),
        open_(std::exchange(other.open_, {})),
        open_left_(std::exchange(other.open_left_, 0)),
        open_size_(std::exchange(other.open_size_, 0)),
        bytes_(std::exchange(other.bytes_, {})),
        mode_(other.mode_) {}
  Storage& operator=(Storage&& other) noexcept {
    if (this != &other) {
      chunks_ = std::move(other.chunks_);
      open_ = std::exchange(other.open_, {});
      open_left_ = std::exchange(other.open_left_, 0);
      open_size_ = std::exchange(other.open_size_, 0);
      bytes_ = std::exchange(other.bytes_, {});
      mode_ = other.mode_;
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
    // such elements are copied as the array's bytes, at once. A storage that
    // measures gives no bytes, and copies nothing.
    const std::span<T> copy = Array<T>(values.size());
    if (copy.empty()) {
      return {};
    }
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
    if (copies.empty()) {
      // A storage that measures counts what each copy keeps, and keeps no
      // copy.
      for (const From& value : values) {
        static_cast<void>(copy_one(value));
      }
      return {};
    }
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
  // frees the chunks without destroying what they hold. A storage that
  // measures counts them, and returns none.
  template <typename T>
  [[nodiscard]] std::span<T> Array(std::size_t count) {
    static_assert(std::is_trivially_destructible_v<T>);
    static_assert(alignof(T) <= shared::prim::kBufferAlignment);
    const std::span<std::byte> bytes = Bytes(count * sizeof(T));
    if (bytes.empty()) {
      return {};
    }
    // SAFETY: Bytes gives count * sizeof(T) bytes that no other array
    // holds, at a multiple of kBufferAlignment, which alignof(T) divides.
    UMBRA_UNSAFE_BUFFER_BEGIN
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): see above.
    return {reinterpret_cast<T*>(bytes.data()), count};
    UMBRA_UNSAFE_BUFFER_END
  }

  // Returns a new chunk of `size` bytes, kept until Clear. A storage that
  // measures counts it, and returns none.
  std::span<std::byte> NewChunk(std::size_t size);

  // Returns `size` bytes at a multiple of kBufferAlignment. They come from
  // the open chunk, a new open chunk, or a chunk of their own. A storage
  // that measures counts them in the same way, and returns none.
  std::span<std::byte> Bytes(std::size_t size);

  // Every chunk the storage allocated.
  std::vector<Chunk> chunks_;
  // The bytes of the open chunk no array holds yet. It is empty in a
  // storage that measures.
  std::span<std::byte> open_;
  // How many bytes of the open chunk no array holds yet, in either mode.
  std::size_t open_left_ = 0;
  // The bytes of the open chunk. It is 0 before the storage opens one.
  std::size_t open_size_ = 0;
  // See bytes().
  base::quantity::Bytes bytes_{0};
  // See Mode.
  Mode mode_ = Mode::kHold;
};

// A prototype, copied, with the storage of each group of members an update
// replaces together.
struct PrototypeCopy {
  // The prototype. Its spans point into the storages below.
  shared::prim::Prototype view;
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
base::quantity::Bytes CopyPrototype(const shared::prim::Prototype& prototype,
                                    PrototypeCopy& copy);

// Applies `updated` to `copy`. It copies the members the flags name, and
// keeps the others. Returns the bytes it copied.
base::quantity::Bytes UpdatePrototype(
    const shared::prim::UpdatedPrototype& updated, PrototypeCopy& copy);

// Return copies of a light, a camera, a material network and a texture. The
// arrays and strings they point to are copied into `storage`. `storage` must
// outlive the copy.
[[nodiscard]] shared::prim::Light CopyOf(const shared::prim::Light& light,
                                         Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] shared::prim::Camera CopyOf(const shared::prim::Camera& camera,
                                          Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] shared::prim::MaterialNetwork CopyOf(
    const shared::prim::MaterialNetwork& material,
    Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] shared::prim::Texture CopyOf(
    const shared::prim::Texture& texture, Storage& storage UMBRA_LIFETIMEBOUND);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
