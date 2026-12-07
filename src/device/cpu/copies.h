// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A CPU device's own copies of the prims a change set gives: views of the
// same types as the change set's, which point into memory the device owns,
// allocated by the thread that copies them, on the device's NUMA node.
//
// The change set's views point into the render delegate's host copies,
// valid only during the commit
// (docs/adr/0013-devices-render-from-their-own-memory.md); a device that
// renders from its own memory copies what it keeps. Its BVHs read these
// copies in place (see src/device/cpu/trace.h), and the copy of a
// prototype is split by the groups of members an update replaces, so that
// an update of its points copies only its points. See
// include/umbra/device/change_set.h for the change flags.

#ifndef UMBRA_DEVICE_CPU_COPIES_H_
#define UMBRA_DEVICE_CPU_COPIES_H_

#include <Imath/ImathMatrix.h>

#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Memory that holds copies of arrays: each stays where it is, so that the
// views into it stay valid, until the storage is cleared or destroyed.
class UMBRA_OWNER Storage {
 public:
  // A copy of `values`, valid until Clear; empty, with no allocation, when
  // `values` is. T must be one of the pools' element types.
  template <typename T>
  [[nodiscard]] std::span<const T> Keep(std::span<const T> values)
      UMBRA_LIFETIMEBOUND {
    if (values.empty()) {
      return {};
    }
    return Own(std::vector<T>(values.begin(), values.end()));
  }

  // A copy of `text`, valid until Clear; empty when `text` is.
  [[nodiscard]] std::string_view Keep(std::string_view text)
      UMBRA_LIFETIMEBOUND;

  // `values`, which it takes, valid until Clear.
  template <typename T>
  [[nodiscard]] std::span<const T> Own(std::vector<T> values)
      UMBRA_LIFETIMEBOUND {
    bytes_ += values.capacity() * sizeof(T);
    // A vector's elements stay where they are when it moves.
    return std::get<Pool<T>>(pools_).emplace_back(std::move(values));
  }

  // Frees every copy: every view into the storage dangles after it.
  void Clear();

  // The bytes of the arrays it holds, as allocated: those of the copies,
  // not the pools' own bookkeeping.
  [[nodiscard]] std::uint64_t bytes() const { return bytes_; }

 private:
  // The arrays of one element type, each kept whole: the outer vector may
  // move them, but their elements stay put.
  template <typename T>
  using Pool = std::vector<std::vector<T>>;

  // One pool per element type the views of render data hold.
  std::tuple<Pool<char>, Pool<device::Float3>, Pool<device::Triangle>,
             Pool<std::uint32_t>, Pool<std::int32_t>, Pool<float>,
             Pool<Imath::M44d>, Pool<device::Primvar>, Pool<device::Instance>,
             Pool<std::span<const device::Float3>>, Pool<device::MaterialId>,
             Pool<device::MaterialNode>, Pool<device::Parameter>,
             Pool<device::Connection>, Pool<std::string_view>,
             Pool<device::LightId>>
      pools_;
  // See bytes().
  std::uint64_t bytes_ = 0;
};

// A prototype, copied, with the storage of each group of members an update
// replaces together.
struct PrototypeCopy {
  // The prototype, its spans into the storages below.
  device::Prototype view;
  // Its path.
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
  // kEmission: its emission, held in the view, which needs no storage.
};

// A light, a camera, a material network or a texture, copied whole.
template <typename View>
struct Copy {
  // The prim, its spans into `storage`.
  View view;
  // Everything `view` points to.
  Storage storage;
};

// The bytes the storages of `copy` hold.
[[nodiscard]] std::uint64_t BytesOf(const PrototypeCopy& copy);

// Copies `prototype` into `copy`, every member. Returns the bytes it
// copied.
std::uint64_t CopyPrototype(const device::Prototype& prototype,
                            PrototypeCopy& copy);

// Applies `updated` to `copy`: copies the members its flags name, and keeps
// the others. Returns the bytes it copied.
std::uint64_t UpdatePrototype(const device::UpdatedPrototype& updated,
                              PrototypeCopy& copy);

// Copies of a light, a camera, a material network and a texture, the
// arrays and strings they point to copied into `storage`, which must
// outlive the copy.
[[nodiscard]] device::Light CopyOf(const device::Light& light,
                                   Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] device::Camera CopyOf(const device::Camera& camera,
                                    Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] device::MaterialNetwork CopyOf(
    const device::MaterialNetwork& material,
    Storage& storage UMBRA_LIFETIMEBOUND);
[[nodiscard]] device::Texture CopyOf(const device::Texture& texture,
                                     Storage& storage UMBRA_LIFETIMEBOUND);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_COPIES_H_
