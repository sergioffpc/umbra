// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device estimates a frame's memory. src/device/cpu/estimate.h says
// what is known to the byte, and what lies within a range. This file gives the
// ranges.
//
// Lists that grow. The commit appends the TLAS's placements and the lights'
// emitters one at a time to lists that double their room when they are full. A
// list of n entries then has room for at least n, and fewer than 2n:
//
//   entries   1   2   3   4   5   ...   8   9   ...  16  17
//   room      1   2   4   4   8   ...   8   16  ...  16  32
//
// So its range is from n entries to 2n. The emitters' minimum is 0: a light
// that emits nothing, such as a portal, adds no emitter, and the estimate does
// not tell which lights do.
//
// Embree's BVHs. Embree lays out the boxes and the triangles of a BVH in blocks
// of its own choosing. Their bytes, as umbra counts them
// (src/device/cpu/embree_memory.h), were measured on scenes from 1 triangle to
// a million, laid out on a surface or at random, and from 1 instance to
// 100,000, still or moving. The ranges hold every measure, with room to spare
// for another processor or another version of Embree:
//
//   what                     measured                      range
//   a BVH of triangles       33 to 64 bytes a triangle,    16 to 256 bytes a
//                            and up to 2.5 KiB for a few   triangle, and up to
//                                                          8 KiB more
//   the BVH of a light       1 to 2.5 KiB                  0 to 8 KiB
//   an instance in the TLAS  330 to 630 bytes, the more    128 bytes to 1 KiB,
//                            the more motion samples       and 256 bytes a
//                                                          motion sample more
//   the TLAS itself          up to 2 KiB                   0 to 8 KiB
//
// The bytes of a prototype's or a light's instances in the TLAS count with the
// prim. Those of the TLAS itself belong to no prim.

#include "estimate.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "bvh.h"
#include "commit.h"
#include "copies.h"
#include "paths.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

namespace umbra::device::cpu::internal {
namespace {

using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::BytesOf;
using ::umbra::contract::metric::ByteRange;
using ::umbra::contract::metric::RangeByKind;
using enum ::umbra::contract::metric::MemoryKind;

// The ranges of Embree's bytes (see the top of this file).
inline constexpr Bytes kLeastPerTriangle(16);
inline constexpr Bytes kMostPerTriangle(256);
inline constexpr Bytes kMostPerBvh = 8U * base::quantity::kKiB;
inline constexpr Bytes kLeastPerInstance(128);
inline constexpr Bytes kMostPerInstance = base::quantity::kKiB;
inline constexpr Bytes kMostPerMotionSample(256);
inline constexpr Bytes kMostTlas = 8U * base::quantity::kKiB;

// The ranges of bytes known to the byte, `kinds`.
RangeByKind Exactly(const contract::metric::HeldByKind& kinds) {
  RangeByKind ranges;
  for (std::size_t kind = 0; kind < contract::metric::kMemoryKinds; ++kind) {
    ranges.ranges.at(kind) = ByteRange::Exactly(kinds.bytes.at(kind));
  }
  return ranges;
}

// The range of a list of `entries` entries of `entry` bytes each, which grows
// by doubling its room (see the top of this file).
ByteRange GrownList(std::uint64_t entries, Bytes entry) {
  return {.minimum = entries * entry, .maximum = 2U * entries * entry};
}

// The range of the bytes that `instances` take in the TLAS.
template <typename Space>
ByteRange TlasRange(
    std::span<const contract::prim::Placement<Space>> instances) {
  ByteRange range{
      .minimum = instances.size() * kLeastPerInstance,
      .maximum = instances.size() * kMostPerInstance,
  };
  for (const contract::prim::Placement<Space>& instance : instances) {
    range.maximum += instance.to_world.size() * kMostPerMotionSample;
  }
  return range;
}

// A prototype's copy whose every storage measures.
PrototypeCopy MeasuringCopy() {
  PrototypeCopy copy;
  for (Storage* const storage : {
           &copy.path,
           &copy.placement,
           &copy.points,
           &copy.topology,
           &copy.primvars,
           &copy.materials,
       }) {
    *storage = Storage(Storage::Mode::kMeasure);
  }
  return copy;
}

// The bytes that `prototype` would take: its record and its copy, its BVH,
// and its instances in the TLAS.
RangeByKind PrototypeRange(const contract::prim::Prototype& prototype) {
  PrototypeCopy copy = MeasuringCopy();
  static_cast<void>(CopyPrototype(prototype, copy));
  RangeByKind kinds = Exactly(PrototypeBytes(copy));
  const std::uint64_t triangles = prototype.triangles.size();
  kinds.at(kStructures) =
      ByteRange{
          .minimum = triangles * kLeastPerTriangle,
          .maximum = (triangles * kMostPerTriangle) + kMostPerBvh,
      } +
      TlasRange(prototype.instances);
  return kinds;
}

// The bytes that `light` would take: its record and its copy and, when rays
// can meet it, the BVH of its shape and its instances in the TLAS.
RangeByKind LightRange(const contract::prim::Light& light) {
  Storage storage(Storage::Mode::kMeasure);
  static_cast<void>(CopyOf(light, storage));
  RangeByKind kinds = Exactly(LightBytes(light, storage.bytes()));
  if (render::backend::light::ShapeOf(light.shape).has_value()) {
    kinds.at(kStructures) = ByteRange{.minimum = {}, .maximum = kMostPerBvh} +
                            TlasRange(light.instances);
  }
  return kinds;
}

// The bytes of the record of `view`, a prim copied whole, and of its copy,
// under `kind`.
template <typename View>
RangeByKind WholeRange(const View& view, contract::metric::MemoryKind kind) {
  Storage storage(Storage::Mode::kMeasure);
  static_cast<void>(CopyOf(view, storage));
  RangeByKind kinds;
  kinds.at(kind) = ByteRange::Exactly(BytesOf<Copy<View>>(1) + storage.bytes());
  return kinds;
}

// The bytes of the records of the TLAS's instances, and of the lights'
// emitters, which every commit makes anew from all the prims.
RangeByKind ListRanges(const contract::prim::ChangeSet& changes) {
  std::uint64_t instances = 0;
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    instances += prototype.instances.size();
  }
  std::uint64_t emitters = 0;
  std::uint64_t placements = 0;
  for (const contract::prim::Light& light : changes.lights.added) {
    if (render::backend::light::ShapeOf(light.shape).has_value()) {
      instances += light.instances.size();
    }
    emitters += light.instances.size();
    for (const contract::prim::LightInstance& instance : light.instances) {
      placements += instance.to_world.size();
    }
  }
  RangeByKind kinds;
  kinds.at(kInstances) = GrownList(instances, BytesOf<Placement>(1));
  // The emitters, their powers and their placements grow; their cumulative
  // sums have room for each emitter and one more, or none.
  const ByteRange grown =
      GrownList(emitters, BytesOf<render::backend::light::Emitter>(1) +
                              BytesOf<double>(1)) +
      GrownList(placements, BytesOf<render::backend::light::Placement>(1));
  kinds.at(kLights) = {
      .minimum = {},
      .maximum = grown.maximum +
                 (emitters == 0 ? Bytes() : BytesOf<float>(emitters + 1)),
  };
  return kinds;
}

// The bytes of no prim: the tables by id, the lists, the TLAS itself, and
// what `products` render with on `threads` threads.
RangeByKind UnownedRange(
    const contract::prim::ChangeSet& changes,
    std::span<const contract::product::FrameParameters> products,
    ArenaThreadCount threads) {
  RangeByKind kinds = ListRanges(changes);
  kinds.at(kMaterials) += ByteRange::Exactly(
      BytesOf<base::colorimetry::Color>(changes.ids.materials.Value()));
  kinds.at(kLights) += ByteRange::Exactly(
      BytesOf<base::colorimetry::Color>(changes.ids.lights.Value()));
  kinds.at(kStructures) = {.minimum = {}, .maximum = kMostTlas};
  if (products.empty()) {
    return kinds;
  }
  // The film is as large as the largest product's. A product with more vars
  // than a film holds does not render.
  std::uint64_t floats = 0;
  for (const contract::product::FrameParameters& product : products) {
    if (const auto layout = contract::film::PlanFilm(product);
        layout.has_value()) {
      floats = std::max<std::uint64_t>(floats, layout->floats.Value());
    }
  }
  kinds.at(kFilms) = ByteRange::Exactly(
      BytesOf<std::byte>(render::backend::sampler::kSamplerCacheSize) +
      BytesOf<render::backend::spectrum::SpectralTables>(1) +
      BytesOf<float>(floats));
  kinds.at(kPaths) = ByteRange::Exactly(BytesOf<PathBuffer>(threads.Value()));
  return kinds;
}

// The bytes each of `views` would take, by `range_of`, into the entries of
// `prims` from `next` on. Returns the position after the last.
template <typename View, typename RangeOf>
std::size_t FillEach(std::span<const View> views, const RangeOf& range_of,
                     std::span<pipeline::PrimEstimate> prims,
                     std::size_t next) {
  for (const View& view : views) {
    prims.subspan(next, 1).front().bytes = range_of(view);
    ++next;
  }
  return next;
}

}  // namespace

void EstimateHeld(const contract::prim::ChangeSet& changes,
                  std::span<const contract::product::FrameParameters> products,
                  ArenaThreadCount threads,
                  pipeline::MemoryEstimate& estimate) {
  const std::span<pipeline::PrimEstimate> prims(estimate.prims);
  // In ListPrims' order: the prototypes, the lights, the materials, the
  // cameras and the textures.
  std::size_t next =
      FillEach(changes.prototypes.added, PrototypeRange, prims, std::size_t{0});
  next = FillEach(changes.lights.added, LightRange, prims, next);
  next = FillEach(
      changes.materials.added,
      [](const contract::prim::MaterialNetwork& material) {
        return WholeRange(material, kMaterials);
      },
      prims, next);
  next = FillEach(
      changes.cameras.added,
      [](const contract::prim::Camera& camera) {
        return WholeRange(camera, kCameras);
      },
      prims, next);
  static_cast<void>(FillEach(
      changes.textures.added,
      [](const contract::prim::Texture& texture) {
        return WholeRange(texture, kTextures);
      },
      prims, next));
  estimate.unowned = UnownedRange(changes, products, threads);
}

}  // namespace umbra::device::cpu::internal
