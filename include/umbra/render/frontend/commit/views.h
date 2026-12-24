// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set builder: it collects what a commit adds, updates and removes,
// and turns it into the change set that every device commits.
//
// The problem. A prim's data is in its host copy, in C++ containers such as
// std::vector and std::string
// (include/umbra/render/frontend/scene/host_copy.h). The commit cannot hand
// those to the devices. The part of umbra that runs the GPUs is a library of
// its own, which takes only plain data. And copying a mesh of millions of
// points once more, only to hand it over, would cost time and memory.
//
// The solution. A device receives a view of the host copy. A view says where
// the data is and how long it is: a span or a string_view into the host copy,
// beside the ids that the commit gave. It owns nothing, so it is cheap to make.
// Each device copies what it needs from there into its own memory.
// include/umbra/render/frontend/scene/host_copy.h explains views, and
// include/umbra/contract/prim/change_set.h the change set.
//
// Arrays of views. Some data is a list of things that hold lists themselves. A
// material is a list of nodes, and each node has its own name and parameters.
// The device needs a list of node views, and the host copy has no such list to
// point into. So the builder makes the list, and keeps it:
//
//   host copy              kept by the builder       change set
//
//   node 0: "wood" ◀────── view of node 0 ◀────┐
//   node 1: "gloss" ◀───── view of node 1      └──── the material's nodes
//
// The change set therefore points into both the host copies and the builder. It
// is valid only while both live.

#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// The prims of one kind that a change set adds, updates and removes, as the
// builder collects them. The change set's spans point into these lists.
template <typename View, typename Id>
struct ChangeLists {
  // Whole views of the prims that the devices do not hold yet.
  std::vector<View> added;
  // Views of the prims that the devices hold. Each replaces what the devices
  // hold of the prim.
  std::vector<View> updated;
  // The ids of the prims that the devices drop. A later commit may reuse
  // them.
  std::vector<Id> removed;
};

// Builds the change set of a commit. The change set holds views of the host
// copies that the builder is given, under the ids that the commit gives
// them. The host copies must outlive the builder. The builder owns the
// arrays of views that the views need. A material or a light refers to its
// textures by the ids in `textures`. `textures` must hold those textures
// when the material or light is added or updated.
class ChangeSetBuilder {
 public:
  explicit ChangeSetBuilder(const HeldTextures& textures UMBRA_LIFETIMEBOUND)
      : textures_(&textures) {}
  ChangeSetBuilder(const ChangeSetBuilder&) = delete;
  ChangeSetBuilder& operator=(const ChangeSetBuilder&) = delete;
  ChangeSetBuilder(ChangeSetBuilder&&) = delete;
  ChangeSetBuilder& operator=(ChangeSetBuilder&&) = delete;
  ~ChangeSetBuilder() = default;

  // Adds the texture `texture` under `prim_id`. The view gives its file and
  // color space, and none of the file's content. A texture is never updated:
  // one of another file or color space is another texture.
  void AddTexture(contract::prim::TextureId prim_id,
                  const scene::Texture& texture UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // Removes the texture `prim_id`, which no material or light reads any more.
  void RemoveTexture(contract::prim::TextureId prim_id);

  // Adds or updates the whole camera `camera` under `prim_id`, or removes the
  // camera `prim_id`.
  void AddCamera(contract::prim::CameraId prim_id,
                 const scene::Camera& camera UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateCamera(contract::prim::CameraId prim_id,
                    const scene::Camera& camera UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveCamera(contract::prim::CameraId prim_id);

  // The view of `camera` with id `prim_id`, as the change set gives it.
  [[nodiscard]] static contract::prim::Camera CameraOf(
      contract::prim::CameraId prim_id,
      const scene::Camera& camera UMBRA_LIFETIMEBOUND);

  // Adds or updates the whole material `network` under `prim_id`, or
  // removes the material `prim_id`. The material names its textures by their
  // ids in the held textures.
  void AddMaterial(contract::prim::MaterialId prim_id,
                   const scene::MaterialNetwork& network
                       UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateMaterial(contract::prim::MaterialId prim_id,
                      const scene::MaterialNetwork& network
                          UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveMaterial(contract::prim::MaterialId prim_id);

  // Adds or updates the whole `light` under `prim_id`, or removes the light
  // `prim_id`. The light has at least one instance. It names its textures by
  // their ids in the held textures.
  void AddLight(contract::prim::LightId prim_id,
                const scene::Light& light UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateLight(contract::prim::LightId prim_id,
                   const scene::Light& light UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveLight(contract::prim::LightId prim_id);

  // Adds `mesh`, with its `instances`, as the prototype `prim_id`. The view
  // gives every member of the mesh.
  void AddPrototype(contract::prim::PrototypeId prim_id,
                    const scene::Mesh& mesh UMBRA_LIFETIME_CAPTURE_BY_THIS,
                    std::span<const scene::Instance> instances
                        UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // Updates the members of `mesh`, and its `instances`, that `changes`
  // names. The view leaves the other members empty, and the device keeps
  // what it holds of them. scene::MeshMemberFlags groups the members.
  void UpdatePrototype(contract::prim::PrototypeId prim_id,
                       const scene::Mesh& mesh UMBRA_LIFETIME_CAPTURE_BY_THIS,
                       std::span<const scene::Instance> instances
                           UMBRA_LIFETIME_CAPTURE_BY_THIS,
                       contract::prim::ChangeFlags changes);
  // Removes the prototype `prim_id`, with its instances.
  void RemovePrototype(contract::prim::PrototypeId prim_id);

  // The change set, with the id counts `ids`. It is valid while the builder
  // and the host copies live.
  [[nodiscard]] contract::prim::ChangeSet Build(
      const contract::prim::IdCounts& ids) const UMBRA_LIFETIMEBOUND;

 private:
  // The arrays of views that the builder keeps, one list of each type. They
  // point into no host copy, such as the instances of a prototype.
  template <typename... Ts>
  using KeptArrays = std::tuple<std::vector<std::vector<Ts>>...>;

  // Keeps `items` until the builder is destroyed, and returns a view of
  // them. Moving a vector keeps its storage where it is, so the view stays
  // valid.
  template <typename T>
  std::span<const T> Keep(std::vector<T> items) {
    auto& arrays = std::get<std::vector<std::vector<T>>>(kept_);
    arrays.push_back(std::move(items));
    return arrays.back();
  }

  // The id of `texture`. `textures_` must hold it.
  [[nodiscard]] contract::prim::TextureId TextureIdOf(
      const scene::Texture& texture) const;
  // The id of `texture`, or empty with no texture.
  [[nodiscard]] std::optional<contract::prim::TextureId> TextureIdOf(
      const std::optional<scene::Texture>& texture) const;
  // The view of `primvar`. Its numbers are floats or integers, and the
  // other span is empty.
  [[nodiscard]] static contract::prim::Primvar PrimvarOf(
      const scene::Primvar& primvar UMBRA_LIFETIMEBOUND);
  // The views of the motion samples of points `samples`.
  std::span<const std::span<const contract::prim::Float3>> PointsOf(
      const std::vector<scene::HostBuffer<contract::prim::Float3>>& samples
          UMBRA_LIFETIMEBOUND);
  // The views of `primvars`, kept. With no primvars it is empty and keeps
  // nothing.
  std::span<const contract::prim::Primvar> PrimvarsOf(
      const std::vector<scene::Primvar>& primvars UMBRA_LIFETIMEBOUND);
  // The views of `instances` of prototypes or of lights, with their
  // primvars, kept.
  template <typename Space>
  std::span<const contract::prim::Placement<Space>> InstancesOf(
      std::span<const scene::Placement<Space>> instances UMBRA_LIFETIMEBOUND);
  // The view of a parameter's `value`:
  // - a string as a string_view;
  // - a texture as its id;
  // - an array of numbers as a span;
  // - a list of strings as kept string_views;
  // - any other value as it is.
  contract::prim::ParameterValue ValueOf(
      const scene::ParameterValue& value UMBRA_LIFETIMEBOUND);
  // The view of `node`, with its parameters and connections kept.
  contract::prim::MaterialNode NodeOf(
      const scene::MaterialNode& node UMBRA_LIFETIMEBOUND);
  // The view of a light's `shape`, with its textures as their ids.
  contract::prim::Light::Shape ShapeOf(
      const scene::Light::Shape& shape UMBRA_LIFETIMEBOUND);
  // The view of the material `network` with id `prim_id`, its nodes kept.
  contract::prim::MaterialNetwork MaterialOf(
      contract::prim::MaterialId prim_id,
      const scene::MaterialNetwork& network UMBRA_LIFETIMEBOUND);
  // The view of `light` with id `prim_id`, its instances kept.
  contract::prim::Light LightOf(contract::prim::LightId prim_id,
                                const scene::Light& light UMBRA_LIFETIMEBOUND);
  // The view of the members of `mesh` and of its `instances` that
  // `changes` names.
  contract::prim::Prototype PrototypeOf(
      contract::prim::PrototypeId prim_id,
      const scene::Mesh& mesh UMBRA_LIFETIMEBOUND,
      std::span<const scene::Instance> instances UMBRA_LIFETIMEBOUND,
      contract::prim::ChangeFlags changes);

  // The textures that the devices hold. A texture's id is found in them.
  const HeldTextures* textures_;
  // Every array of views made, until the builder is destroyed.
  KeptArrays<std::span<const contract::prim::Float3>, contract::prim::Primvar,
             contract::prim::Instance, contract::prim::LightInstance,
             contract::prim::Parameter, contract::prim::Connection,
             contract::prim::MaterialNode, std::string_view>
      kept_;
  // The prototypes the change set gives. They are kept apart from
  // ChangeLists, because an update carries its change flags beside its view.
  std::vector<contract::prim::Prototype> added_prototypes_;
  std::vector<contract::prim::UpdatedPrototype> updated_prototypes_;
  std::vector<contract::prim::PrototypeId> removed_prototypes_;
  // The lights, materials, cameras and textures that the change set gives.
  ChangeLists<contract::prim::Light, contract::prim::LightId> lights_;
  ChangeLists<contract::prim::MaterialNetwork, contract::prim::MaterialId>
      materials_;
  ChangeLists<contract::prim::Camera, contract::prim::CameraId> cameras_;
  ChangeLists<contract::prim::Texture, contract::prim::TextureId>
      texture_changes_;
};

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
