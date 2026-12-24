// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a commit gives the materials to the devices, in the change set. It counts
// the prototypes that read each material, and warns about the materials.
// include/umbra/render/frontend/delegate/material.h explains what a material
// network is.
//
// 1. Hold each material prim that synced by its path. The material is its
//    network, or a fallback material made for it when it does not translate.
//    Its textures replace those it read before, and it is added or updated.
// 2. As each prototype commits, it reads the materials of its keys. umbra's two
//    materials are made and added on their first read. Every read counts.
// 3. Once the geometry has committed, remove each material that no prototype
//    reads, if its prim is gone or it is one of umbra's. Release its textures.

#include "commit_materials.h"

#include <pxr/usd/sdf/path.h>

#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

#include "umbra/base/diagnostic/plural.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/material.h"
#include "umbra/render/frontend/delegate/material_prim.h"
#include "umbra/render/frontend/delegate/own_materials.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::commit {
namespace {

// The materials, the textures and the terminals that the warnings about
// materials report.
class MaterialTallies {
 public:
  // Counts the material at `path` in what its translation reports.
  void Add(const pxr::SdfPath& path,
           const delegate::TranslatedMaterial& translation) {
    if (!translation.network.has_value()) {
      untranslated_.Add(path, translation.network.error());
    }
    for (const delegate::UnresolvedTexture& texture : translation.unresolved) {
      unresolved_.Add(texture.node, texture.asset);
    }
    for (const std::string& terminal : translation.unsupported_terminals) {
      terminals_[terminal].Add(path);
    }
  }

  // Warns once for each tally that counts a material.
  void Report(Warnings& warnings) const {
    ReportUntranslated(warnings);
    ReportUnresolved(warnings);
    ReportTerminals(warnings);
  }

 private:
  // Warns of the materials that do not translate, with the first and why.
  void ReportUntranslated(Warnings& warnings) const;
  // Warns of the textures that do not resolve, with the first node.
  void ReportUnresolved(Warnings& warnings) const;
  // Warns once for each terminal umbra does not render, of the materials
  // that connect it.
  void ReportTerminals(Warnings& warnings) const;

  // The materials that do not translate, with why.
  Tally untranslated_;
  // The texture nodes whose file does not resolve, with the asset path.
  Tally unresolved_;
  // The materials that connect each terminal umbra does not render, by
  // terminal.
  std::map<std::string, Tally> terminals_;
};

void MaterialTallies::ReportUntranslated(Warnings& warnings) const {
  if (!untranslated_.IsEmpty()) {
    warnings.Warn(std::format(
        "{} {} not translate, rendered with the fallback material ({}: "
        "{})",
        untranslated_.count(),
        base::diagnostic::Plural(untranslated_.count().Value(), "material does",
                                 "materials do"),
        untranslated_.First(), untranslated_.detail()));
  }
}

void MaterialTallies::ReportUnresolved(Warnings& warnings) const {
  if (!unresolved_.IsEmpty()) {
    warnings.Warn(std::format(
        "{} {} not resolve, rendered with {} node's fallback value "
        "({}: {})",
        unresolved_.count(),
        base::diagnostic::Plural(unresolved_.count().Value(), "texture does",
                                 "textures do"),
        base::diagnostic::Plural(unresolved_.count().Value(), "its", "their"),
        unresolved_.First(), unresolved_.detail()));
  }
}

void MaterialTallies::ReportTerminals(Warnings& warnings) const {
  for (const auto& [terminal, tally] : terminals_) {
    warnings.Warn(std::format(
        "{} {} a {}, which umbra does not render yet; {} "
        "surface is rendered ({})",
        tally.count(),
        base::diagnostic::Plural(tally.count().Value(), "material connects",
                                 "materials connect"),
        terminal,
        base::diagnostic::Plural(tally.count().Value(), "its", "their"),
        tally.First()));
  }
}

// The textures the parameters of `node` read, in order, as a lazy view.
auto TexturesOf(const scene::MaterialNode& node) {
  return node.parameters |
         std::views::transform([](const scene::Parameter& parameter) {
           return std::get_if<scene::Texture>(&parameter.value);
         }) |
         std::views::filter(
             [](const scene::Texture* texture) { return texture != nullptr; }) |
         std::views::transform(
             [](const scene::Texture* texture) { return *texture; });
}

// The textures the parameters of `network` read, node after node, in
// order. They are what the material holds in the textures table.
std::vector<scene::Texture> TexturesOf(const scene::MaterialNetwork& network) {
  return std::ranges::to<std::vector>(
      network.nodes |
      std::views::transform(
          [](const scene::MaterialNode& node) { return TexturesOf(node); }) |
      std::views::join);
}

}  // namespace

HeldMaterial& Materials::Commit(const std::string& key,
                                const scene::MaterialNetwork& network) {
  const auto [entry, added] = ledger_->materials.Hold(key);
  HeldMaterial& held = entry.second;
  textures_->Swap(held.textures, TexturesOf(network));
  if (added) {
    changes_->AddMaterial(held.id, network);
  } else {
    changes_->UpdateMaterial(held.id, network);
  }
  return held;
}

void Materials::CommitPrim(const pxr::SdfPath& path,
                           const delegate::MaterialPrim& prim) {
  // A translation that failed is an error that stops the render, such as an
  // asset inside a package. Nothing is committed.
  if (!prim.translation().has_value()) {
    if (!fatal_.has_value()) {
      fatal_ = prim.translation().error();
    }
    return;
  }
  const scene::MaterialNetwork* network = prim.network();
  if (network == nullptr) {
    scene::MaterialNetwork& fallback =
        made_.emplace_back(delegate::FallbackMaterial());
    fallback.path = path.GetString();
    network = &fallback;
  }
  Commit(path.GetString(), *network);
}

void Materials::CommitPrims() {
  for (const auto& [path, prim] : prims_->materials) {
    if (prim->IsChanged()) {
      CommitPrim(path, *prim);
    }
  }
}

std::string Materials::KeyOf(const pxr::SdfPath& material,
                             delegate::DisplayColor display_color) const {
  if (prims_->materials.contains(material)) {
    return material.GetString();
  }
  return std::string(display_color == delegate::DisplayColor::kPresent
                         ? delegate::kDisplayColorMaterial
                         : delegate::kFallbackMaterial);
}

std::vector<contract::prim::MaterialId> Materials::Read(
    const std::vector<std::string>& keys) {
  std::vector<contract::prim::MaterialId> ids;
  ids.reserve(keys.size());
  for (const std::string& key : keys) {
    // One of umbra's two materials is missing until its first read. So is
    // the material of a prim whose translation is an error. That error stops
    // the render, so the fallback material it gets here is never rendered.
    HeldMaterial* held = ledger_->materials.Find(key);
    if (held == nullptr) {
      held =
          &Commit(key, made_.emplace_back(key == delegate::kDisplayColorMaterial
                                              ? delegate::DisplayColorMaterial()
                                              : delegate::FallbackMaterial()));
    }
    held->readers += ReaderCount(1);
    ids.push_back(held->id);
  }
  return ids;
}

void Materials::Unread(const std::vector<std::string>& keys) {
  for (const std::string& key : keys) {
    ledger_->materials.at(key).readers -= ReaderCount(1);
  }
}

void Materials::RemoveUnread() {
  ledger_->materials.RemoveIf(
      [this](const std::string& key, const HeldMaterial& held) {
        return held.readers == ReaderCount() &&
               !prims_->materials.contains(pxr::SdfPath(key));
      },
      [this](const HeldMaterial& held) {
        textures_->Unread(held.textures);
        changes_->RemoveMaterial(held.id);
      });
}

std::optional<contract::prim::MaterialId> Materials::DisplayColorId() const {
  const HeldMaterial* const held =
      ledger_->materials.Find(std::string(delegate::kDisplayColorMaterial));
  if (held == nullptr) {
    return std::nullopt;
  }
  return held->id;
}

void Materials::Report(Warnings& warnings) const {
  MaterialTallies tallies;
  for (const auto& [path, material] : prims_->materials) {
    if (material->IsChanged() && material->translation().has_value()) {
      tallies.Add(path, *material->translation());
    }
  }
  tallies.Report(warnings);
}

}  // namespace umbra::render::frontend::commit
