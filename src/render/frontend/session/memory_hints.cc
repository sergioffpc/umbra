// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the rules of a check's hints decide
// (include/umbra/render/frontend/session/memory_hints.h, which explains the
// rules and their formulas).
//
// - The bytes too many are the frame's maximum less the capacity. A frame
//   with none fires no rule.
// - DicingHint reads the diced mesh of the largest maximum. Its share and
//   the rate it needs decide.
// - TextureSizeHint reads every texture, and keeps the one that saves the
//   most among those that pass.

#include "umbra/render/frontend/session/memory_hints.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/hints.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/device/pipeline/memory_check.h"
#include "umbra/device/pipeline/memory_tree.h"
#include "umbra/render/frontend/session/frame_estimate.h"
#include "umbra/render/frontend/subdivision/dicing.h"

namespace umbra::render::frontend::session {
namespace {

using ::umbra::base::quantity::Bytes;
using ::umbra::base::quantity::Fraction;
using ::umbra::contract::metric::Hint;

// The bytes of `bytes` as a double, for the ratios of the rules.
double ValueOf(Bytes bytes) { return static_cast<double>(bytes.Value()); }

// Whether `part` is at least `share` of `whole`.
bool IsAtLeastShare(Bytes part, Bytes whole, Fraction share) {
  return ValueOf(part) >= ValueOf(whole) * static_cast<double>(share.Value());
}

// The bytes too many of `frame`, or none when it fits.
std::optional<Bytes> ExcessOf(const MemoryShortfall& frame) {
  if (frame.bytes.maximum <= frame.capacity) {
    return std::nullopt;
  }
  return frame.bytes.maximum - frame.capacity;
}

// `value` rounded up to a tenth.
double UpToTenth(double value) { return std::ceil(value * 10.0) / 10.0; }

// The texels across, a power of two, at or above `covered`, and at least 1.
std::uint32_t PowerOfTwoAbove(subdivision::Pixels<double> covered) {
  const double pixels = std::max(covered.Value(), 1.0);
  return std::bit_ceil(static_cast<std::uint32_t>(std::ceil(pixels)));
}

// The bytes that `texture` saves at `smaller` texels across.
Bytes SavedBytes(const TextureFigures& texture, std::uint32_t smaller) {
  const double kept = static_cast<double>(smaller) /
                      static_cast<double>(texture.texels.Value());
  return Bytes(static_cast<std::uint64_t>(ValueOf(texture.bytes.maximum) *
                                          (1.0 - (kept * kept))));
}

// The dicing-rate hint of `mesh` in `frame`, diced at `rate`, which
// `coarser` cuts to `kept` of its triangles.
Hint DicingHintOf(const MemoryShortfall& frame, const DicedMesh& mesh,
                  subdivision::Pixels<double> rate,
                  subdivision::Pixels<double> coarser, Fraction kept) {
  return {
      .rule = "dicing-rate",
      .render_node = {},
      .device = frame.devices,
      .figures =
          {
              {.name = "mesh_bytes", .value = ValueOf(mesh.bytes.maximum)},
              {.name = "frame_bytes", .value = ValueOf(frame.bytes.maximum)},
              {.name = "capacity_bytes", .value = ValueOf(frame.capacity)},
              {
                  .name = "triangles",
                  .value = static_cast<double>(mesh.triangles.Value()),
              },
              {.name = "dicing_rate", .value = rate.Value()},
              {.name = "coarser_rate", .value = coarser.Value()},
          },
      .finding = std::format(
          "{} takes {} of the {} that {} takes on {}, in {} triangles diced "
          "at {}.",
          mesh.path, mesh.bytes.maximum, frame.bytes.maximum, frame.label,
          frame.devices, mesh.triangles, rate),
      .remedy = std::format(
          "Set umbra:dicingRate to {} on the RenderSettings prim. Its "
          "triangles fall to about {:.0}, and the frame fits {}.",
          coarser.Value(), kept, frame.capacity),
  };
}

// The texture-size hint of `texture` in `frame`, which a texture of
// `smaller` texels across saves `saving` of.
Hint TextureHintOf(const MemoryShortfall& frame, const TextureFigures& texture,
                   std::uint32_t smaller, Bytes saving) {
  return {
      .rule = "texture-size",
      .render_node = {},
      .device = frame.devices,
      .figures =
          {
              {
                  .name = "texture_bytes",
                  .value = ValueOf(texture.bytes.maximum),
              },
              {.name = "frame_bytes", .value = ValueOf(frame.bytes.maximum)},
              {.name = "capacity_bytes", .value = ValueOf(frame.capacity)},
              {
                  .name = "texels",
                  .value = static_cast<double>(texture.texels.Value()),
              },
              {.name = "covered_pixels", .value = texture.covered.Value()},
          },
      .finding = std::format(
          "{} is {} texels across, and covers about {} across in {}.",
          texture.path, texture.texels,
          subdivision::Pixels<double>(std::round(texture.covered.Value())),
          frame.label),
      .remedy = std::format(
          "A texture of {} texels across shows the same, and takes {} less.",
          smaller, saving),
  };
}

// Whether `texture` is far larger than its pixels, and takes at least
// kTextureShare of `frame`.
bool IsOversized(const TextureFigures& texture, const MemoryShortfall& frame) {
  return IsAtLeastShare(texture.bytes.maximum, frame.bytes.maximum,
                        kTextureShare) &&
         static_cast<double>(texture.texels.Value()) >=
             kTexelsPerPixel * std::max(texture.covered.Value(), 1.0);
}

// The diced meshes of `tree`, of a frame whose diced paths are `diced`.
std::vector<DicedMesh> DicedMeshesOf(const device::pipeline::MemoryTree& tree,
                                     const std::set<std::string>& diced) {
  std::vector<DicedMesh> meshes;
  for (const device::pipeline::MemoryNode& node : tree.nodes) {
    if (node.prim.has_value() &&
        std::holds_alternative<contract::prim::PrototypeId>(*node.prim) &&
        diced.contains(node.path)) {
      meshes.push_back({
          .path = node.path,
          .bytes = node.bytes.total(),
          .triangles =
              node.triangles.value_or(contract::metric::TriangleCount()),
      });
    }
  }
  return meshes;
}

// The dicing hint of `group`, from the trees of `devices` and the facts of
// `frames`, named `names`. None for a group whose frame fits, or that the
// devices do not hold.
std::optional<Hint> GroupHint(
    const device::pipeline::DeviceGroup& group,
    std::span<const device::pipeline::CheckedDevice> devices,
    std::span<const FrameEstimate> frames, std::span<const std::string> names) {
  const std::size_t frame = group.frame.Position();
  if (!group.capacity.has_value() ||
      group.judgment.bytes.maximum <= *group.capacity ||
      group.devices.empty() || frame >= frames.size() ||
      frame >= names.size()) {
    return std::nullopt;
  }
  const auto device = std::ranges::find(devices, group.devices.front(),
                                        &device::pipeline::CheckedDevice::name);
  if (device == devices.end() || frame >= device->frames.size()) {
    return std::nullopt;
  }
  const FrameEstimate& facts = frames.subspan(frame).front();
  const std::set<std::string> diced(facts.diced.begin(), facts.diced.end());
  const MemoryShortfall shortfall{
      .devices = device::pipeline::DeviceNames(group.devices),
      .bytes = group.judgment.bytes,
      .capacity = *group.capacity,
      .label = names.subspan(frame).front(),
  };
  return DicingHint(shortfall, DicedMeshesOf(device->frames.at(frame), diced),
                    facts.dicing_rate);
}

}  // namespace

std::optional<Hint> DicingHint(const MemoryShortfall& frame,
                               std::span<const DicedMesh> meshes,
                               subdivision::Pixels<double> rate) {
  const std::optional<Bytes> excess = ExcessOf(frame);
  const auto largest = std::ranges::max_element(
      meshes, {}, [](const DicedMesh& mesh) { return mesh.bytes.maximum; });
  if (!excess.has_value() || largest == meshes.end()) {
    return std::nullopt;
  }
  const double bytes = ValueOf(largest->bytes.maximum);
  const double most_saved =
      bytes * (1.0 - (1.0 / (kMostRateFactor * kMostRateFactor)));
  if (!IsAtLeastShare(largest->bytes.maximum, frame.bytes.maximum,
                      kDicedShare) ||
      ValueOf(*excess) > most_saved) {
    return std::nullopt;
  }
  const double needed =
      rate.Value() * std::sqrt(bytes / (bytes - ValueOf(*excess)));
  const subdivision::Pixels<double> coarser(UpToTenth(needed));
  const double factor = rate.Value() / coarser.Value();
  return DicingHintOf(frame, *largest, rate, coarser,
                      Fraction(static_cast<float>(factor * factor)));
}

std::optional<Hint> TextureSizeHint(const MemoryShortfall& frame,
                                    std::span<const TextureFigures> textures) {
  const std::optional<Bytes> excess = ExcessOf(frame);
  if (!excess.has_value()) {
    return std::nullopt;
  }
  const TextureFigures* UMBRA_NULLABLE best = nullptr;
  Bytes best_saving;
  for (const TextureFigures& texture : textures) {
    if (!IsOversized(texture, frame)) {
      continue;
    }
    const Bytes saving = SavedBytes(texture, PowerOfTwoAbove(texture.covered));
    if (saving >= *excess && (best == nullptr || saving > best_saving)) {
      best = &texture;
      best_saving = saving;
    }
  }
  if (best == nullptr) {
    return std::nullopt;
  }
  return TextureHintOf(frame, *best, PowerOfTwoAbove(best->covered),
                       best_saving);
}

std::vector<Hint> CheckHints(
    std::span<const device::pipeline::DeviceGroup> groups,
    std::span<const device::pipeline::CheckedDevice> devices,
    std::span<const FrameEstimate> frames, std::span<const std::string> names) {
  std::vector<Hint> hints;
  for (const device::pipeline::DeviceGroup& group : groups) {
    auto hint = GroupHint(group, devices, frames, names);
    if (hint.has_value() && std::ranges::none_of(hints, [&](const Hint& other) {
          return contract::metric::IsSameFinding(*hint, other);
        })) {
      hints.push_back(*std::move(hint));
    }
  }
  return hints;
}

}  // namespace umbra::render::frontend::session
