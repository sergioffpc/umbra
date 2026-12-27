// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Prototype of issue 1406, never to be merged. Renders the passes of a product
// as each Config says, times the stages, and replays the texture tiles that the
// hits read through a simulated cache.
//
// The simulated cache belongs to the device. It holds whole texture tiles, and
// lets go of the least recently used one first. It follows ADR 0086:
//
// - A thread looks up the tile of each hit, in the order that it shades them.
// - A path whose tile is missing waits, in the queue of its thread. The paths
//   that wait for one tile in one queue share its read.
// - The thread reads the tiles of its queue at the end of the step, or as soon
//   as they fill its share of half of the cache. So the tiles that a path waits
//   for always fit.

#include "proto.h"

#include <OpenImageIO/imageio.h>
#include <Ptexture.h>
#include <oneapi/tbb/blocked_range2d.h>
#include <oneapi/tbb/blocked_range3d.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>

#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>

#include "bvh.h"
#include "held.h"
#include "paths.h"
#include "proto_textures.h"
#include "render.h"
#include "stages.h"
#include "trace.h"
#include "umbra/base/bridge/embree/conversions.h"
#include "umbra/base/core/proto.h"
#include "umbra/render/backend/integrator/camera_samples.h"

namespace umbra::device::cpu::internal::proto {
namespace {

// The bytes that Ptex aims at in a tile (PtexIO.h).
constexpr std::size_t kTileBytes = 65536;

struct Texture {
  std::string file;
  std::vector<std::int8_t> ulog2;  // −1 for a face of one color
  std::vector<std::int8_t> vlog2;
  std::uint32_t pixel_bytes = 3;
  // The number of the first tile of each face, level after level.
  std::vector<std::vector<std::uint32_t>> first;
};

struct Mesh {
  const contract::prim::Prototype* view = nullptr;
  std::span<const float> uv;
  std::span<const std::uint32_t> uv_indices;
  contract::prim::PrimvarRate rate = contract::prim::PrimvarRate::kPerCorner;
  // The Ptex face of each source face, when some have not 4 corners.
  std::vector<std::uint32_t> ptex_faces;
};

std::vector<Texture> textures;
std::vector<std::int32_t> texture_of_material;
std::vector<Mesh> meshes;
std::vector<std::uint32_t> tile_bytes;
// The 64 KiB of its texture that each tile lies in, were the tiles laid out one
// after another.
std::vector<std::uint32_t> tile_block;
std::uint32_t blocks = 0;

std::pair<int, int> TileRes(const Texture& texture, int ulog2, int vlog2) {
  const std::size_t bytes =
      (std::size_t{1} << (ulog2 + vlog2)) * texture.pixel_bytes;
  const std::size_t ratio = bytes / kTileBytes;
  const int split = ratio <= 1 ? 0 : std::bit_width(ratio) - 1;
  if (split == 0) {
    return {ulog2, vlog2};
  }
  const int sum = ulog2 + vlog2 - split;
  const int tile_u = std::min((sum + 1) / 2, ulog2);
  return {tile_u, std::min(sum - tile_u, vlog2)};
}

// The coarsest level that the file holds of a face. Ptex stores the levels
// whose sides both have at least 4 texels.
int LastLevel(int ulog2, int vlog2) {
  return std::max(0, std::min(ulog2, vlog2) - 2);
}

void ReadHeader(Texture& texture) {
  Ptex::String error;
  PtexTexture* const file = PtexTexture::open(texture.file.c_str(), error);
  if (file == nullptr) {
    std::fprintf(stderr, "proto: %s: %s\n", texture.file.c_str(),
                 error.c_str());
    return;
  }
  texture.pixel_bytes = static_cast<std::uint32_t>(
      file->numChannels() * Ptex::DataSize(file->dataType()));
  for (int face = 0; face < file->numFaces(); ++face) {
    const Ptex::FaceInfo& info = file->getFaceInfo(face);
    texture.ulog2.push_back(info.isConstant() ? -1 : info.res.ulog2);
    texture.vlog2.push_back(info.isConstant() ? -1 : info.res.vlog2);
  }
  file->release();
}

void NumberTiles(Texture& texture) {
  int levels = 1;
  for (std::size_t face = 0; face < texture.ulog2.size(); ++face) {
    levels = std::max(levels,
                      LastLevel(texture.ulog2[face], texture.vlog2[face]) + 1);
  }
  std::size_t bytes = 0;
  for (int level = 0; level < levels; ++level) {
    std::vector<std::uint32_t>& first = texture.first.emplace_back(
        std::vector<std::uint32_t>(texture.ulog2.size(), kNoTile));
    for (std::size_t face = 0; face < first.size(); ++face) {
      const int ulog2 = texture.ulog2[face];
      const int vlog2 = texture.vlog2[face];
      if (ulog2 < 0 || level > LastLevel(ulog2, vlog2)) {
        continue;
      }
      first[face] = static_cast<std::uint32_t>(tile_bytes.size());
      const auto [tile_u, tile_v] =
          TileRes(texture, ulog2 - level, vlog2 - level);
      const auto size = static_cast<std::uint32_t>(
          (std::size_t{1} << (tile_u + tile_v)) * texture.pixel_bytes);
      const int tiles = 1 << (ulog2 + vlog2 - 2 * level - tile_u - tile_v);
      for (int tile = 0; tile < tiles; ++tile) {
        tile_bytes.push_back(size);
        tile_block.push_back(blocks +
                             static_cast<std::uint32_t>(bytes / kTileBytes));
        bytes += size;
      }
    }
  }
  blocks += static_cast<std::uint32_t>(bytes / kTileBytes) + 1;
}

void LoadTextures(const Held& held) {
  const auto& files = umbra::proto::TheTextures().file_of_material;
  std::map<std::string, std::int32_t> index;
  held.materials.ForEach([&](contract::prim::MaterialId id, const auto& copy) {
    const auto number = std::to_underlying(id);
    texture_of_material.resize(
        std::max<std::size_t>(texture_of_material.size(), number + 1), -1);
    const auto file = files.find(std::string(copy.view.path));
    if (file == files.end() || file->second.empty()) {
      return;
    }
    const auto [entry, added] = index.try_emplace(
        file->second, static_cast<std::int32_t>(textures.size()));
    if (added) {
      textures.emplace_back().file = file->second;
    }
    texture_of_material[number] = entry->second;
  });
  tbb::parallel_for(std::size_t{0}, textures.size(),
                    [](std::size_t i) { ReadHeader(textures[i]); });
  for (Texture& texture : textures) {
    NumberTiles(texture);
  }
  std::size_t faces = 0;
  for (const Texture& texture : textures) {
    faces += texture.ulog2.size();
  }
  std::fprintf(stderr,
               "proto: %zu materials with a file, %zu files, %zu faces, %zu "
               "tiles, %.1f GB, %u blocks\n",
               files.size(), textures.size(), faces, tile_bytes.size(),
               std::accumulate(tile_bytes.begin(), tile_bytes.end(), 0.0) / 1e9,
               blocks);
}

// The UV textures: one file of a texture, or one UDIM of a set.
struct MapFile {
  struct Level {
    int width = 0;
    int height = 0;
    int tile_width = 0;
    int tile_height = 0;
    std::uint32_t first = 0;
  };
  std::string file;
  std::vector<Level> levels;
  std::uint32_t pixel_bytes = 0;
  bool tiled = false;
};
struct Map {
  bool udim = false;
  std::map<int, MapFile> files;  // by UDIM, or 0
};

bool uv_mode = false;
std::vector<Map> maps;                             // by texture id
std::vector<std::vector<std::uint32_t>> maps_of_material;  // by material id

void ReadMapHeader(MapFile& map) {
  const std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(map.file);
  if (in == nullptr) {
    std::fprintf(stderr, "proto: cannot read %s\n", map.file.c_str());
    return;
  }
  map.pixel_bytes = static_cast<std::uint32_t>(in->spec().pixel_bytes(true));
  map.tiled = in->spec().tile_width > 0;
  if (!map.tiled) {
    // As if it were made into a mipmapped file of 64 x 64 texels a tile.
    int width = in->spec().width;
    int height = in->spec().height;
    for (;;) {
      map.levels.push_back({width, height, 64, 64, 0});
      if (width == 1 && height == 1) {
        return;
      }
      width = std::max(1, width / 2);
      height = std::max(1, height / 2);
    }
  }
  for (int level = 0; in->seek_subimage(0, level); ++level) {
    const OIIO::ImageSpec& spec = in->spec();
    map.levels.push_back(
        {spec.width, spec.height, spec.tile_width, spec.tile_height, 0});
  }
}

void LoadMaps(const Held& held) {
  held.textures.ForEach([&](contract::prim::TextureId id, const auto& copy) {
    const auto number = std::to_underlying(id);
    if (maps.size() <= number) {
      maps.resize(number + 1);
    }
    Map& map = maps[number];
    const std::string file(copy.view.file);
    const std::size_t at = file.find("<UDIM>");
    if (at == std::string::npos) {
      map.files[0].file = file;
      return;
    }
    map.udim = true;
    for (int udim = 1001; udim <= 1100; ++udim) {
      std::string name = file;
      name.replace(at, 6, std::to_string(udim));
      if (std::ifstream(name).good()) {
        map.files[udim].file = name;
      }
    }
  });
  held.materials.ForEach([&](contract::prim::MaterialId id, const auto& copy) {
    const auto number = std::to_underlying(id);
    if (maps_of_material.size() <= number) {
      maps_of_material.resize(number + 1);
      texture_of_material.resize(number + 1, -1);
    }
    std::set<std::uint32_t> ids;
    for (const contract::prim::MaterialNode& node : copy.view.nodes) {
      for (const contract::prim::Parameter& parameter : node.parameters) {
        if (const auto* const texture =
                std::get_if<contract::prim::TextureId>(&parameter.value)) {
          ids.insert(std::to_underlying(*texture));
        }
      }
    }
    maps_of_material[number].assign(ids.begin(), ids.end());
  });
  // One file may serve several textures, of other color spaces.
  std::map<std::string, MapFile> headers;
  for (Map& map : maps) {
    for (auto& [udim, file] : map.files) {
      headers[file.file].file = file.file;
    }
  }
  std::vector<MapFile*> all;
  for (auto& [name, header] : headers) {
    all.push_back(&header);
  }
  tbb::parallel_for(std::size_t{0}, all.size(),
                    [&](std::size_t i) { ReadMapHeader(*all[i]); });
  std::size_t untiled = 0;
  std::map<std::string, int> kinds;
  for (MapFile* const map : all) {
    std::size_t bytes = 0;
    untiled += map->tiled ? 0 : 1;
    for (MapFile::Level& level : map->levels) {
      level.first = static_cast<std::uint32_t>(tile_bytes.size());
      const int across = (level.width + level.tile_width - 1) / level.tile_width;
      const int down =
          (level.height + level.tile_height - 1) / level.tile_height;
      const auto size = static_cast<std::uint32_t>(
          level.tile_width * level.tile_height) * map->pixel_bytes;
      for (int tile = 0; tile < across * down; ++tile) {
        tile_bytes.push_back(size);
        tile_block.push_back(blocks +
                             static_cast<std::uint32_t>(bytes / kTileBytes));
        bytes += size;
      }
    }
    blocks += static_cast<std::uint32_t>(bytes / kTileBytes) + 1;
    if (!map->levels.empty()) {
      const MapFile::Level& top = map->levels[0];
      ++kinds[std::to_string(top.width) + "x" + std::to_string(top.height) +
              " tiles " + std::to_string(top.tile_width) + "x" +
              std::to_string(top.tile_height) + " levels " +
              std::to_string(map->levels.size()) + " bytes " +
              std::to_string(map->pixel_bytes)];
    }
  }
  for (Map& map : maps) {
    for (auto& [udim, file] : map.files) {
      file = headers[file.file];
    }
  }
  for (const auto& [kind, count] : kinds) {
    std::fprintf(stderr, "proto: %d files %s\n", count, kind.c_str());
  }
  std::fprintf(stderr,
               "proto: %zu textures, %zu files, %zu not tiled, %zu tiles, "
               "%.1f GB, %u blocks\n",
               maps.size(), all.size(), untiled, tile_bytes.size(),
               std::accumulate(tile_bytes.begin(), tile_bytes.end(), 0.0) / 1e9,
               blocks);
}

void LoadMeshes(const Held& held) {
  std::size_t mismatched = 0;
  std::size_t without_uv = 0;
  held.prototypes.ForEach([&](contract::prim::PrototypeId id,
                              const PrototypeRecord& record) {
    const auto number = std::to_underlying(id);
    if (meshes.size() <= number) {
      meshes.resize(number + 1);
      source_faces.resize(number + 1);
    }
    Mesh& mesh = meshes[number];
    mesh.view = &record.copy.view;
    source_faces[number] = mesh.view->source_faces;
    for (const contract::prim::Primvar& primvar : mesh.view->primvars) {
      if (primvar.name == (uv_mode ? "st" : umbra::proto::kFaceUv) &&
          primvar.components.Value() == 2) {
        mesh.uv = primvar.floats;
        mesh.uv_indices = primvar.indices;
        mesh.rate = primvar.rate;
      }
    }
    without_uv += mesh.uv.empty() ? 1 : 0;
    std::uint32_t total = 0;
    bool quads = true;
    for (const std::uint32_t count : mesh.view->face_vertex_counts) {
      mesh.ptex_faces.push_back(total);
      total += count == 4 ? 1 : count;
      quads = quads && count == 4;
    }
    if (quads) {
      std::vector<std::uint32_t>().swap(mesh.ptex_faces);
    }
    if (!uv_mode && mesh.view->triangle_materials.empty() &&
        !mesh.view->materials.empty()) {
      const std::int32_t texture =
          texture_of_material.at(std::to_underlying(mesh.view->materials[0]));
      if (texture >= 0 &&
          textures[static_cast<std::size_t>(texture)].ulog2.size() != total) {
        ++mismatched;
      }
    }
  });
  std::fprintf(stderr,
               "proto: %zu meshes, %zu with other faces than their texture, "
               "%zu without (u, v)\n",
               meshes.size(), mismatched, without_uv);
}

// The side of the square, in meters, that covers as much of the world as the
// whole source face would, were all of it like the triangle that `hit` met.
// Also the (u, v) of the hit in the face.
struct OnFace {
  float side = 0.0F;
  float u = 0.0F;
  float v = 0.0F;
};

OnFace OnFaceOf(const RenderState& state, const Mesh& mesh, const Hit& hit,
                base::quantity::ShutterFraction time) {
  const std::size_t triangle = hit.primitive.Position();
  const auto to_world =
      base::bridge::embree::InstanceToWorld<base::math::Object>(
          state.held.top.get(), hit.placement.Position(), time);
  std::array<base::math::Pointf<base::math::World>, 3> at{};
  std::array<float, 3> u{};
  std::array<float, 3> v{};
  for (std::size_t corner = 0; corner < 3; ++corner) {
    at[corner] = to_world(
        mesh.view->points[0][mesh.view->triangles[triangle][corner]].value);
    std::size_t value =
        mesh.rate == contract::prim::PrimvarRate::kPerVertex
            ? mesh.view->triangles[triangle][corner]
            : triangle * 3 + corner;
    if (!mesh.uv_indices.empty()) {
      value = mesh.uv_indices[value];
    }
    u[corner] = mesh.uv[value * 2];
    v[corner] = mesh.uv[value * 2 + 1];
  }
  const auto one = at[1] - at[0];
  const auto two = at[2] - at[0];
  const float x = one.y() * two.z() - one.z() * two.y();
  const float y = one.z() * two.x() - one.x() * two.z();
  const float z = one.x() * two.y() - one.y() * two.x();
  const float world = std::sqrt(x * x + y * y + z * z);
  const float face =
      std::fabs((u[1] - u[0]) * (v[2] - v[0]) - (u[2] - u[0]) * (v[1] - v[0]));
  const float w = 1.0F - hit.u - hit.v;
  if (uv_mode) {
    return {.side = face > 0.0F ? std::sqrt(world / face) : 0.0F,
            .u = w * u[0] + hit.u * u[1] + hit.v * u[2],
            .v = w * v[0] + hit.u * v[1] + hit.v * v[2]};
  }
  return {
      .side = face > 0.0F ? std::sqrt(world / face) : 0.0F,
      .u = std::clamp(w * u[0] + hit.u * u[1] + hit.v * u[2], 0.0F, 0.999999F),
      .v = std::clamp(w * v[0] + hit.u * v[1] + hit.v * v[2], 0.0F, 0.999999F),
  };
}

struct Job {
  Config config;
  std::vector<Log> logs;
  std::string timing;
};

// Texture tiles that wait for a step's end, by thread, and the cache.
class Cache {
 public:
  // The queues take up to `budget` bytes of tiles in all before they are read.
  Cache(std::span<const std::uint32_t> bytes, std::uint64_t capacity,
        std::uint64_t budget, std::size_t queues)
      : bytes_(bytes),
        capacity_(capacity),
        budget_(budget / queues),
        links_(bytes.size()),
        resident_(bytes.size(), 0),
        seen_(bytes.size(), 0),
        waits_(bytes.size(), kNoTile),
        queues_(queues) {}

  void Lookup(std::uint32_t tile, std::uint32_t queue) {
    if (resident_[tile] != 0) {
      Touch(tile);
      return;
    }
    if (waits_[tile] == queue) {
      return;  // shares the read
    }
    // A tile that two queues wait for keeps only the last. The other queue may
    // then list it twice, which Flush reads once.
    waits_[tile] = queue;
    Queue& waiting = queues_[queue];
    waiting.tiles.push_back(tile);
    waiting.bytes += bytes_[tile];
    if (waiting.bytes >= budget_) {
      Flush(queue);
    }
  }

  // The bounce whose hits ask for the tiles.
  void SetBounce(std::uint32_t bounce) { bounce_ = std::min(bounce, 3U); }

  void Flush(std::uint32_t queue) {
    Queue& waiting = queues_[queue];
    for (const std::uint32_t tile : waiting.tiles) {
      if (waits_[tile] == queue) {
        waits_[tile] = kNoTile;
      }
      if (resident_[tile] != 0) {
        Touch(tile);
        continue;
      }
      ++reads;
      read_bytes += bytes_[tile];
      ++by_bounce[bounce_];
      if (seen_[tile] == 0) {
        seen_[tile] = 1;
        ++first_reads;
        ++first_by_bounce[bounce_];
      }
      Insert(tile);
    }
    waiting.tiles.clear();
    waiting.bytes = 0;
  }

  std::uint64_t reads = 0;
  std::uint64_t first_reads = 0;
  std::uint64_t read_bytes = 0;
  std::array<std::uint64_t, 4> by_bounce{};
  std::array<std::uint64_t, 4> first_by_bounce{};

 private:
  struct Link {
    std::uint32_t older = kNoTile;
    std::uint32_t newer = kNoTile;
  };
  struct Queue {
    std::vector<std::uint32_t> tiles;
    std::uint64_t bytes = 0;
  };

  void Unlink(std::uint32_t tile) {
    const Link link = links_[tile];
    (link.older == kNoTile ? oldest_ : links_[link.older].newer) = link.newer;
    (link.newer == kNoTile ? newest_ : links_[link.newer].older) = link.older;
  }
  void Append(std::uint32_t tile) {
    links_[tile] = {.older = newest_, .newer = kNoTile};
    (newest_ == kNoTile ? oldest_ : links_[newest_].newer) = tile;
    newest_ = tile;
  }
  void Touch(std::uint32_t tile) {
    if (tile != newest_) {
      Unlink(tile);
      Append(tile);
    }
  }
  void Insert(std::uint32_t tile) {
    Append(tile);
    resident_[tile] = 1;
    held_ += bytes_[tile];
    while (held_ > capacity_ && oldest_ != tile) {
      const std::uint32_t old = oldest_;
      Unlink(old);
      resident_[old] = 0;
      held_ -= bytes_[old];
    }
  }

  std::span<const std::uint32_t> bytes_;
  std::uint64_t capacity_;
  std::uint64_t budget_;
  std::uint64_t held_ = 0;
  std::uint32_t bounce_ = 0;
  std::uint32_t oldest_ = kNoTile;
  std::uint32_t newest_ = kNoTile;
  std::vector<Link> links_;
  std::vector<std::uint8_t> resident_;
  std::vector<std::uint8_t> seen_;
  std::vector<std::uint32_t> waits_;
  std::vector<Queue> queues_;
};

// A run of a step's requests, short enough for the threads to interleave.
struct Slice {
  std::uint64_t time = 0;
  std::uint64_t first = 0;
  std::uint32_t queue = 0;
  std::uint32_t count : 28 = 0;
  std::uint32_t bounce : 3 = 0;
  std::uint32_t last : 1 = 0;
};

std::vector<Slice> SlicesOf(const Job& job) {
  constexpr std::uint32_t kSlice = 256;
  std::vector<Slice> slices;
  for (std::uint32_t thread = 0; thread < job.logs.size(); ++thread) {
    for (const Step& step : job.logs[thread].steps) {
      for (std::uint32_t at = 0; at < step.count; at += kSlice) {
        const std::uint32_t count = std::min(kSlice, step.count - at);
        // The waves of design C belong to the device, and follow one another.
        const std::uint64_t time =
            job.config.device_wave
                ? step.begin
                : step.begin + (step.end - step.begin) * at / step.count;
        slices.push_back({.time = time,
                          .first = step.first + at,
                          .queue = thread,
                          .count = count,
                          .bounce = std::min(step.bounce, 7U),
                          .last = at + count == step.count});
      }
    }
  }
  if (!job.config.device_wave) {
    std::ranges::stable_sort(slices, {}, &Slice::time);
    return slices;
  }
  // A thread takes a wave whole, so its slices are in order already.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> waves;
  slices.clear();
  for (std::uint32_t thread = 0; thread < job.logs.size(); ++thread) {
    for (std::uint32_t i = 0; i < job.logs[thread].steps.size(); ++i) {
      waves.emplace_back(thread, i);
    }
  }
  std::ranges::stable_sort(waves, {}, [&](const auto& wave) {
    return job.logs[wave.first].steps[wave.second].wave;
  });
  for (const auto& [thread, i] : waves) {
    const Step& step = job.logs[thread].steps[i];
    slices.push_back({.time = 0,
                      .first = step.first,
                      .queue = thread,
                      .count = step.count,
                      .bounce = std::min(step.bounce, 7U),
                      .last = 1});
  }
  return slices;
}

std::string Describe(const Config& config) {
  std::ostringstream out;
  out << config.tile << ' ' << config.wave_passes << ' ' << config.batch_passes
      << ' ' << config.passes << ' ' << config.sort_rays << ' '
      << config.sort_hits << ' ' << config.spread;
  if (!config.stops.empty()) {
    out << ' ' << config.order << ' ' << config.plan;
  }
  return out.str();
}

void Simulate(Job& job, std::ostream& out, std::mutex& mutex) {
  // Numbers the tiles that the render reads anew, without gaps, so the cache's
  // tables are small. The numbers keep the order of the files.
  std::vector<std::uint32_t> number(tile_bytes.size(), 0);
  std::uint64_t requests = 0;
  for (const Log& log : job.logs) {
    requests += log.requests.size();
    for (const std::uint32_t tile : log.requests) {
      number[tile] = 1;
    }
  }
  std::vector<std::uint32_t> bytes;
  std::vector<std::uint32_t> block_of;
  std::uint32_t last_block = kNoTile;
  std::uint32_t block_count = 0;
  for (std::size_t tile = 0; tile < number.size(); ++tile) {
    if (number[tile] == 0) {
      continue;
    }
    number[tile] = static_cast<std::uint32_t>(bytes.size());
    bytes.push_back(tile_bytes[tile]);
    if (tile_block[tile] != last_block) {
      last_block = tile_block[tile];
      ++block_count;
    }
    block_of.push_back(block_count - 1);
  }
  for (Log& log : job.logs) {
    for (std::uint32_t& tile : log.requests) {
      tile = number[tile];
    }
  }
  std::vector<std::uint32_t>().swap(number);
  const std::vector<std::uint32_t> block_bytes(block_count, kTileBytes);
  const std::uint64_t all =
      std::accumulate(bytes.begin(), bytes.end(), std::uint64_t{0});
  const std::vector<Slice> slices = SlicesOf(job);
  const auto replay = [&](double share, bool by_block, bool endless) {
    const std::span<const std::uint32_t> sizes = by_block ? block_bytes : bytes;
    const std::uint64_t total =
        by_block ? std::uint64_t{block_count} * kTileBytes : all;
    // A plan names its caches in MB, and the others in shares of the texels.
    const bool planned = !job.config.stops.empty();
    const auto capacity =
        static_cast<std::uint64_t>(planned ? share * 1e6 : share * total);
    Cache cache(sizes, capacity, endless ? ~std::uint64_t{0} : capacity / 2,
                job.config.device_wave ? 1 : job.logs.size());
    for (const Slice& slice : slices) {
      const std::uint32_t queue = job.config.device_wave ? 0 : slice.queue;
      cache.SetBounce(slice.bounce);
      const std::span<const std::uint32_t> read =
          std::span(job.logs[slice.queue].requests)
              .subspan(slice.first, slice.count);
      for (const std::uint32_t tile : read) {
        cache.Lookup(by_block ? block_of[tile] : tile, queue);
      }
      if (slice.last != 0) {
        cache.Flush(queue);
      }
    }
    std::ostringstream line;
    line << "reads " << (job.config.device_wave ? "C " : "AB ")
         << Describe(job.config) << ' '
         << (by_block  ? "block"
             : endless ? "endless"
                       : "tile")
         << ' ' << share << ' ' << requests << ' ' << cache.reads << ' '
         << cache.first_reads << ' ' << cache.read_bytes << ' ' << total;
    if (planned) {
      line << " bounces";
      for (const std::uint64_t count : cache.by_bounce) {
        line << ' ' << count;
      }
      line << " first";
      for (const std::uint64_t count : cache.first_by_bounce) {
        line << ' ' << count;
      }
    }
    const std::scoped_lock lock(mutex);
    out << line.str() << std::endl;
  };
  std::vector<std::jthread> threads;
  if (!job.config.stops.empty()) {
    for (const double megabytes : {8, 32, 64, 128, 256, 1024, 4096}) {
      threads.emplace_back(replay, megabytes, false, false);
      threads.emplace_back(replay, megabytes, true, false);
    }
    return;
  }
  for (const double share : {0.01, 0.05, 0.2}) {
    threads.emplace_back(replay, share, false, false);
  }
  threads.emplace_back(replay, 0.05, true, false);
  threads.emplace_back(replay, 0.05, false, true);
}

std::vector<Config> ReadConfigs(const char* file) {
  std::ifstream in(file);
  std::vector<Config> configs;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream text(line);
    std::string mode;
    Config next;
    if (line.starts_with("plan ")) {
      // plan <tile> <wave passes> <passes> <sort hits> <order> <stops>, where
      // the stops are every:<n>, or geo:<first>:<factor>.
      int hits = 0;
      text >> mode >> next.tile >> next.wave_passes >> next.passes >> hits >>
          next.order >> next.plan;
      next.sort_hits = hits != 0;
      next.record = true;
      std::uint32_t first = 0;
      std::uint32_t factor = 0;
      if (std::sscanf(next.plan.c_str(), "geo:%u:%u", &first, &factor) == 2) {
        for (std::uint32_t stop = first; stop <= next.passes / 2;
             stop *= factor) {
          next.stops.push_back(stop);
        }
      } else if (std::sscanf(next.plan.c_str(), "every:%u", &first) == 1) {
        for (std::uint32_t stop = first; stop < next.passes; stop += first) {
          next.stops.push_back(stop);
        }
      }
      next.stops.push_back(next.passes);
      next.batch_passes = next.wave_passes;
      configs.push_back(next);
      continue;
    }
    int rays = 0;
    int hits = 0;
    if (line.starts_with('#') ||
        !(text >> mode >> next.tile >> next.wave_passes >> next.batch_passes >>
          next.passes >> rays >> hits >> next.spread)) {
      continue;
    }
    next.record = mode != "time";
    next.device_wave = mode == "device";
    next.sort_rays = rays != 0;
    next.sort_hits = hits != 0;
    configs.push_back(next);
  }
  return configs;
}

contract::product::PixelWindow TileAt(const contract::product::PixelWindow& all,
                                      int size, int row, int column) {
  const int left = all.first.x() + column * size;
  const int top = all.first.y() + row * size;
  return {
      .first = {left, top},
      .end = {std::min(left + size, all.end.x()),
              std::min(top + size, all.end.y())},
  };
}

PathBuffer& Mine(const RenderState& state) {
  return *state.paths.at(
      static_cast<std::size_t>(tbb::this_task_arena::current_thread_index()));
}

// The place of the cell (x, y) along a Hilbert curve over a square of `side`
// cells, a power of 2.
std::uint32_t HilbertIndex(std::uint32_t side, std::uint32_t x,
                           std::uint32_t y) {
  std::uint32_t index = 0;
  for (std::uint32_t half = side / 2; half > 0; half /= 2) {
    const std::uint32_t right = (x & half) != 0 ? 1 : 0;
    const std::uint32_t up = (y & half) != 0 ? 1 : 0;
    index += half * half * ((3 * right) ^ up);
    if (up == 0) {
      if (right == 1) {
        x = side - 1 - x;
        y = side - 1 - y;
      }
      std::swap(x, y);
    }
  }
  return index;
}

// The image tiles, as (row, column), in the order that the threads take them.
std::vector<std::pair<int, int>> TilesInOrder(int rows, int columns) {
  std::vector<std::pair<int, int>> tiles;
  for (int row = 0; row < rows; ++row) {
    for (int column = 0; column < columns; ++column) {
      tiles.emplace_back(row, column);
    }
  }
  if (config.order == "hilbert" || config.order == "texture") {
    const auto side = std::bit_ceil(
        static_cast<std::uint32_t>(std::max(rows, columns)));
    std::ranges::sort(tiles, {}, [side](const std::pair<int, int>& tile) {
      return HilbertIndex(side, static_cast<std::uint32_t>(tile.second),
                          static_cast<std::uint32_t>(tile.first));
    });
  }
  using Tile = std::pair<int, int>;  // row, column
  if (config.order == "snake") {
    std::ranges::sort(tiles, {}, [columns](const Tile& tile) {
      return tile.first * columns + (tile.first % 2 == 0
                                         ? tile.second
                                         : columns - 1 - tile.second);
    });
  } else if (config.order == "morton") {
    std::ranges::sort(tiles, {}, [](const Tile& tile) {
      return Spread3(static_cast<std::uint64_t>(tile.second)) |
             Spread3(static_cast<std::uint64_t>(tile.first)) << 1;
    });
  } else if (config.order == "spiral") {
    // Ring after ring from the center, and around each ring.
    std::ranges::sort(tiles, {}, [rows, columns](const Tile& tile) {
      const float y = static_cast<float>(tile.first) -
                      static_cast<float>(rows / 2);
      const float x = static_cast<float>(tile.second) -
                      static_cast<float>(columns / 2);
      return std::pair(std::max(std::fabs(x), std::fabs(y)),
                       std::atan2(y, x));
    });
  }
  return tiles;
}

// Reorders the image tiles after the first sweep, so that those whose camera
// rays read the same texture tiles follow one another. Each image tile keeps
// the 16 texture tiles that it asked for most. From one image tile, the next is
// the one that shares the most of them, or else the next along the curve.
void OrderByTexture(const RenderState& state, int columns,
                    std::vector<std::pair<int, int>>& tiles) {
  const std::size_t count = tiles.size();
  std::vector<std::vector<std::uint32_t>> asked(count);
  for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
    for (const Step& step : paths->log.steps) {
      if (step.bounce == 0) {
        const auto begin = paths->log.requests.begin() +
                           static_cast<std::ptrdiff_t>(step.first);
        asked[step.image_tile].insert(asked[step.image_tile].end(), begin,
                                      begin + step.count);
      }
    }
  }
  std::vector<std::vector<std::uint32_t>> top(count);
  tbb::parallel_for(std::size_t{0}, count, [&](std::size_t i) {
    std::ranges::sort(asked[i]);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> most;
    for (std::size_t at = 0; at < asked[i].size();) {
      std::size_t end = at;
      while (end < asked[i].size() && asked[i][end] == asked[i][at]) {
        ++end;
      }
      most.emplace_back(static_cast<std::uint32_t>(end - at), asked[i][at]);
      at = end;
    }
    std::ranges::sort(most, std::greater<>());
    most.resize(std::min<std::size_t>(most.size(), 16));
    for (const auto& [times, tile] : most) {
      top[i].push_back(tile);
    }
  });
  std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> users;
  for (const auto& [row, column] : tiles) {
    const auto i = static_cast<std::uint32_t>(row * columns + column);
    for (const std::uint32_t tile : top[i]) {
      users[tile].push_back(i);
    }
  }
  std::vector<std::uint8_t> done(count, 0);
  std::vector<std::uint32_t> shared(count, 0);
  std::vector<std::pair<int, int>> ordered;
  std::size_t next = 0;
  std::int64_t now = -1;
  while (ordered.size() < count) {
    std::int64_t best = -1;
    std::vector<std::uint32_t> touched;
    if (now >= 0) {
      for (const std::uint32_t tile : top[static_cast<std::size_t>(now)]) {
        std::vector<std::uint32_t>& list = users[tile];
        std::erase_if(list, [&](std::uint32_t i) { return done[i] != 0; });
        for (const std::uint32_t i : list) {
          if (shared[i]++ == 0) {
            touched.push_back(i);
          }
          if (best < 0 || shared[i] > shared[static_cast<std::size_t>(best)]) {
            best = i;
          }
        }
      }
      for (const std::uint32_t i : touched) {
        shared[i] = 0;
      }
    }
    while (best < 0) {
      const auto i = static_cast<std::size_t>(tiles[next].first * columns +
                                              tiles[next].second);
      ++next;
      if (done[i] == 0) {
        best = static_cast<std::int64_t>(i);
      }
    }
    now = best;
    done[static_cast<std::size_t>(now)] = 1;
    ordered.emplace_back(static_cast<int>(now / columns),
                         static_cast<int>(now % columns));
  }
  tiles = std::move(ordered);
}

// Renders `config.passes` passes, and returns the seconds.
double Render(RenderState& state) {
  using base::quantity::PassIndex;
  const contract::product::PixelWindow window = state.inputs.window;
  const int size = static_cast<int>(config.tile);
  const int rows = (window.height() + size - 1) / size;
  const int columns = (window.width() + size - 1) / size;
  const int batches = static_cast<int>(
      (config.passes + config.batch_passes - 1) / config.batch_passes);
  state.inputs.passes = {.first = PassIndex(0),
                         .end = PassIndex(config.passes)};
  const RenderState& read = state;
  const std::span<float> film(state.film.planes);
  const auto render = [&](int batch, int row, int column) {
    PathBuffer& paths = Mine(read);
    const std::uint32_t first =
        static_cast<std::uint32_t>(batch) * config.batch_passes;
    paths.passes = {
        .first = PassIndex(first),
        .end = PassIndex(std::min(first + config.batch_passes, config.passes))};
    paths.wave =
        static_cast<std::uint32_t>((batch * rows + row) * columns + column);
    const std::uint64_t start = Now();
    RenderImageTile(read, paths, TileAt(window, size, row, column), film);
    paths.ticks.total += Now() - start;
  };
  const auto start = std::chrono::steady_clock::now();
  if (!config.stops.empty()) {
    std::vector<std::pair<int, int>> tiles = TilesInOrder(rows, columns);
    std::uint32_t begin = 0;
    for (const std::uint32_t stop : config.stops) {
      const auto one = [&](int row, int column) {
        PathBuffer& paths = Mine(read);
        paths.passes = {.first = PassIndex(begin), .end = PassIndex(stop)};
        paths.image_tile = static_cast<std::uint32_t>(row * columns + column);
        const std::uint64_t began = Now();
        RenderImageTile(read, paths, TileAt(window, size, row, column), film);
        paths.ticks.total += Now() - began;
      };
      if (config.order == "tbb") {
        tbb::parallel_for(tbb::blocked_range2d<int>(0, rows, 0, columns),
                          [&](const tbb::blocked_range2d<int>& range) {
                            for (int row = range.rows().begin();
                                 row < range.rows().end(); ++row) {
                              for (int column = range.cols().begin();
                                   column < range.cols().end(); ++column) {
                                one(row, column);
                              }
                            }
                          });
      } else {
        // Every thread takes the next image tile, from one counter.
        std::atomic<std::size_t> next = 0;
        tbb::parallel_for(
            std::size_t{0}, state.paths.size(),
            [&](std::size_t) {
              for (std::size_t i = next++; i < tiles.size(); i = next++) {
                one(tiles[i].first, tiles[i].second);
              }
            },
            tbb::simple_partitioner());
      }
      if (begin == 0 && config.order == "texture") {
        OrderByTexture(state, columns, tiles);
      }
      begin = stop;
    }
  } else if (config.record) {
    // Batch after batch, as the device renders.
    for (int batch = 0; batch < batches; ++batch) {
      tbb::parallel_for(tbb::blocked_range2d<int>(0, rows, 0, columns),
                        [&](const tbb::blocked_range2d<int>& range) {
                          for (int row = range.rows().begin();
                               row < range.rows().end(); ++row) {
                            for (int column = range.cols().begin();
                                 column < range.cols().end(); ++column) {
                              render(batch, row, column);
                            }
                          }
                        });
    }
  } else {
    // All the batches at once, so that no thread waits for the last image tiles
    // of each. A core whose other thread idles runs faster, which would favor
    // the large image tiles.
    tbb::parallel_for(
        tbb::blocked_range3d<int>(0, batches, 0, rows, 0, columns),
        [&](const tbb::blocked_range3d<int>& range) {
          for (int batch = range.pages().begin(); batch < range.pages().end();
               ++batch) {
            for (int row = range.rows().begin(); row < range.rows().end();
                 ++row) {
              for (int column = range.cols().begin();
                   column < range.cols().end(); ++column) {
                render(batch, row, column);
              }
            }
          }
        });
  }
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
      .count();
}

// Makes the buffers fit before the clock starts, on every thread.
void Prepare(RenderState& state) {
  kPixelsPerBlock = config.tile * config.tile;
  kPathsPerWave = config.WavePaths();
  for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
    paths->ticks = {};
    paths->log = {};
    paths->traced = {};
  }
  if (!config.device_wave) {
    tbb::parallel_for(std::size_t{0}, state.paths.size(),
                      [&](std::size_t i) { state.paths[i]->Fit(); });
  }
}

void PreparePixelAngle(const RenderState& state) {
  const auto& window = state.inputs.window;
  const int x = (window.first.x() + window.end.x()) / 2;
  const int y = (window.first.y() + window.end.y()) / 2;
  const auto ray = [&](int column) {
    return render::backend::camera::GenerateRay(
               state.inputs.camera, {column, y},
               {.filter = {0.0F, 0.0F},
                .lens = {0.5F, 0.5F},
                .time = base::quantity::ShutterFraction(0.0F)})
        .direction.AsVector();
  };
  const auto apart = ray(x + 1) - ray(x);
  pixel_angle = std::sqrt(apart.x() * apart.x() + apart.y() * apart.y() +
                          apart.z() * apart.z());
  const auto box = WorldBoundsOf(state.held.top.get());
  bounds.low = {box.Min().x(), box.Min().y(), box.Min().z()};
  bounds.scale = {1048575.0F / (box.Max().x() - box.Min().x()),
                  1048575.0F / (box.Max().y() - box.Min().y()),
                  1048575.0F / (box.Max().z() - box.Min().z())};
  std::fprintf(stderr,
               "proto: pixel angle %g, bounds %g %g %g to %g %g %g, a path "
               "takes %zu bytes\n",
               pixel_angle, box.Min().x(), box.Min().y(), box.Min().z(),
               box.Max().x(), box.Max().y(), box.Max().z(),
               sizeof(render::backend::sampler::Sampler) + sizeof(Ray) +
                   sizeof(render::backend::spectrum::PathWavelengths) +
                   3 * sizeof(render::backend::spectrum::SampledSpectrum) +
                   sizeof(render::backend::integrator::FirstSurface) +
                   sizeof(render::backend::integrator::Scattering) +
                   sizeof(Hit) + sizeof(PendingLight) + 4 * 3);
}

void ReportTiming(const RenderState& state, double seconds, double hertz,
                  std::ostream& out) {
  Ticks sum;
  contract::pass::RayCounts rays;
  for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
    const Ticks& ticks = paths->ticks;
    sum.camera += ticks.camera;
    sum.bounce += ticks.bounce;
    sum.shadow += ticks.shadow;
    sum.sort_bounce += ticks.sort_bounce;
    sum.sort_shadow += ticks.sort_shadow;
    sum.sort_hits += ticks.sort_hits;
    sum.shade += ticks.shade;
    sum.total += ticks.total;
    sum.embree_bounce += ticks.embree_bounce;
    sum.embree_shadow += ticks.embree_shadow;
    rays += paths->traced;
  }
  out << "time AB " << Describe(config) << ' ' << seconds << ' '
      << rays.camera.Value() << ' ' << rays.bounce.Value() << ' '
      << rays.shadow.Value();
  // Thread seconds.
  for (const std::uint64_t ticks :
       {sum.camera, sum.bounce, sum.shadow, sum.embree_bounce,
        sum.embree_shadow, sum.sort_bounce, sum.sort_shadow, sum.sort_hits,
        sum.shade, sum.total}) {
    out << ' ' << static_cast<double>(ticks) / hertz;
  }
  out << std::endl;
}

// Records the texture tile of each map of the material that the hit reads.
void RequestMaps(const RenderState& state, Log& log, const Hit& hit,
                 base::quantity::ShutterFraction time, float width,
                 std::uint32_t bounces) {
  const std::size_t material = hit.material.has_value()
                                   ? std::to_underlying(*hit.material)
                                   : maps_of_material.size();
  if (material >= maps_of_material.size() ||
      maps_of_material[material].empty()) {
    ++log.untextured;
    log.bare.resize(texture_of_material.size() + 1);
    ++log.bare[std::min(material, texture_of_material.size())];
    return;
  }
  const Mesh& mesh = meshes[std::to_underlying(
      std::get<contract::prim::PrototypeId>(hit.prim))];
  if (mesh.uv.empty() ||
      (mesh.rate != contract::prim::PrimvarRate::kPerVertex &&
       mesh.rate != contract::prim::PrimvarRate::kPerCorner)) {
    ++log.unmapped;
    return;
  }
  const OnFace on = OnFaceOf(state, mesh, hit, time);
  const float left = std::floor(on.u);
  const float bottom = std::floor(on.v);
  const int udim = 1001 + static_cast<int>(left) + 10 * static_cast<int>(bottom);
  bool read = false;
  for (const std::uint32_t number : maps_of_material[material]) {
    const Map& map = maps[number];
    const auto entry = map.files.find(map.udim ? udim : 0);
    if (entry == map.files.end() || entry->second.levels.empty()) {
      continue;
    }
    const std::vector<MapFile::Level>& levels = entry->second.levels;
    const float texel =
        on.side / std::sqrt(static_cast<float>(levels[0].width) *
                            static_cast<float>(levels[0].height));
    const float ratio = texel > 0.0F ? width / texel : 1.0F;
    const auto wanted = static_cast<std::size_t>(
        ratio <= 1.0F ? 0.0F : std::min(std::log2(ratio), 30.0F));
    const MapFile::Level& level = levels[std::min(wanted, levels.size() - 1)];
    const int x = std::clamp(
        static_cast<int>((on.u - left) * static_cast<float>(level.width)), 0,
        level.width - 1);
    const int y = std::clamp(static_cast<int>((1.0F - (on.v - bottom)) *
                                              static_cast<float>(level.height)),
                             0, level.height - 1);
    const int across = (level.width + level.tile_width - 1) / level.tile_width;
    log.requests.push_back(level.first +
                           static_cast<std::uint32_t>(
                               y / level.tile_height * across +
                               x / level.tile_width));
    ++log.by_bounce[std::min<std::size_t>(bounces, 15)];
    read = true;
  }
  log.unmapped += read ? 0 : 1;
}

double Hertz() {
  const auto start = std::chrono::steady_clock::now();
  const std::uint64_t ticks = Now();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  return static_cast<double>(Now() - ticks) /
         std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
             .count();
}

}  // namespace

void Request(const RenderState& state, PathBuffer& paths, std::uint32_t path,
             const Hit& hit, std::uint32_t bounces) {
  Log& log = paths.log;
  ++log.hits;
  const Ray& ray = At(paths.rays, path);
  const float width =
      At(paths.width, path) + At(paths.spread, path) * hit.parameter.Value();
  At(paths.width, path) = width;
  At(paths.spread, path) = config.spread;
  if (uv_mode) {
    RequestMaps(state, log, hit, ray.time, width, bounces);
    return;
  }
  const std::int32_t index =
      hit.material.has_value()
          ? texture_of_material[std::to_underlying(*hit.material)]
          : -1;
  if (index < 0) {
    ++log.untextured;
    log.bare.resize(texture_of_material.size() + 1);
    ++log.bare[hit.material.has_value() ? std::to_underlying(*hit.material)
                                        : texture_of_material.size()];
    return;
  }
  const Texture& texture = textures[static_cast<std::size_t>(index)];
  const Mesh& mesh = meshes[std::to_underlying(
      std::get<contract::prim::PrototypeId>(hit.prim))];
  if (mesh.uv.empty()) {
    ++log.unmapped;
    return;
  }
  std::uint32_t face = mesh.view->source_faces[hit.primitive.Position()];
  if (!mesh.ptex_faces.empty()) {
    face = mesh.ptex_faces[face];
  }
  if (face >= texture.ulog2.size()) {
    ++log.unmapped;
    return;
  }
  const int ulog2 = texture.ulog2[face];
  const int vlog2 = texture.vlog2[face];
  if (ulog2 < 0) {
    ++log.constant;
    return;
  }
  const OnFace on = OnFaceOf(state, mesh, hit, ray.time);
  const float texel =
      on.side / std::exp2(0.5F * static_cast<float>(ulog2 + vlog2));
  const float ratio = texel > 0.0F ? width / texel : 1.0F;
  const int wanted =
      ratio <= 1.0F ? 0 : static_cast<int>(std::min(std::log2(ratio), 30.0F));
  // Ptex keeps the mean of each face in its header.
  if (wanted >= std::max(ulog2, vlog2) && wanted > 0) {
    ++log.constant;
    return;
  }
  const int level = std::min(wanted, LastLevel(ulog2, vlog2));
  const auto [tile_u, tile_v] = TileRes(texture, ulog2 - level, vlog2 - level);
  const int across = ulog2 - level - tile_u;
  const int down = vlog2 - level - tile_v;
  const auto column =
      static_cast<std::uint32_t>(on.u * static_cast<float>(1 << across));
  const auto row =
      static_cast<std::uint32_t>(on.v * static_cast<float>(1 << down));
  log.requests.push_back(texture.first[static_cast<std::size_t>(level)][face] +
                         (row << across) + column);
  ++log.by_bounce[std::min<std::size_t>(bounces, 15)];
}

void Run(RenderState& state) {
  running = true;
  const char* const out_file = std::getenv("UMBRA_PROTO_OUT");
  std::ofstream out(out_file == nullptr ? "/dev/stderr" : out_file,
                    std::ios::app);
  std::mutex mutex;
  const double hertz = Hertz();
  uv_mode = std::getenv("UMBRA_PROTO_UV") != nullptr;
  if (uv_mode) {
    LoadMaps(state.held);
  } else {
    LoadTextures(state.held);
  }
  LoadMeshes(state.held);
  PreparePixelAngle(state);
  // The color that every material has: umbra gives 0.18 to one with a texture.
  if (const char* const albedo = std::getenv("UMBRA_PROTO_ALBEDO")) {
    const float gray = std::strtof(albedo, nullptr);
    for (auto& color : state.held.base_colors) {
      color = base::colorimetry::Color{.rgb = {gray, gray, gray}};
    }
  }
  bool told_bare = false;
  std::vector<std::jthread> simulations;
  std::atomic<int> live = 0;
  for (const Config& next : ReadConfigs(std::getenv("UMBRA_PROTO"))) {
    // The timings run on a quiet machine. The others may overlap the replays
    // of three renders before.
    while (live > (next.record && next.stops.empty() ? 2 : 0)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    config = next;
    Prepare(state);
    const double seconds = Render(state);
    if (!config.record) {
      const std::scoped_lock lock(mutex);
      ReportTiming(state, seconds, hertz, out);
      continue;
    }
    auto job = std::make_shared<Job>();
    job->config = config;
    Log sum;
    for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
      sum.hits += paths->log.hits;
      sum.untextured += paths->log.untextured;
      sum.constant += paths->log.constant;
      sum.unmapped += paths->log.unmapped;
      for (std::size_t i = 0; i < 16; ++i) {
        sum.by_bounce[i] += paths->log.by_bounce[i];
      }
      sum.bare.resize(texture_of_material.size() + 1);
      for (std::size_t i = 0; i < paths->log.bare.size(); ++i) {
        sum.bare[i] += paths->log.bare[i];
      }
      job->logs.push_back(std::exchange(paths->log, {}));
    }
    if (!told_bare) {
      told_bare = true;
      state.held.materials.ForEach(
          [&](contract::prim::MaterialId id, const auto& copy) {
            const std::uint64_t count = sum.bare[std::to_underlying(id)];
            if (count > sum.hits / 200) {
              const std::string path(copy.view.path);
              std::fprintf(stderr, "proto: no texture %5.1f%% %s\n",
                           100.0 * count / sum.hits, path.c_str());
            }
          });
    }
    {
      const std::scoped_lock lock(mutex);
      out << "hits " << Describe(config) << ' ' << sum.hits << " untextured "
          << sum.untextured << " constant " << sum.constant << " unmapped "
          << sum.unmapped << " by bounce";
      for (const std::uint64_t count : sum.by_bounce) {
        out << ' ' << count;
      }
      out << " s " << seconds << std::endl;
    }
    ++live;
    simulations.emplace_back([job, &out, &mutex, &live] {
      Simulate(*job, out, mutex);
      --live;
    });
  }
  simulations.clear();
  out.flush();
  std::_Exit(0);
}

}  // namespace umbra::device::cpu::internal::proto
