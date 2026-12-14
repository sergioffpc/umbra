// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set of a commit, as views of the host copies
// (docs/adr/0013-devices-render-from-their-own-memory.md): what turns the
// host copies the prims synced into the plain data every device commits.
//
// A device receives a host copy as a view: spans and string_views into its
// arrays, with the ids the commit assigns, that own nothing, so that it
// copies what it needs into its own memory and the GPU module never holds
// a C++ container of the delegate's. See src/delegate/host_copy.h. The
// arrays of views a view itself needs (the instances of a prototype, the
// nodes of a material) have no host copy to point into; the builder makes
// and keeps them, so the change set lives exactly as long as the builder
// and the host copies.

#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "host_copy.h"
#include "ledger.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The prims of one kind a change set adds, updates and removes, as the
// builder collects them: the storage the change set's spans point into.
template <typename View, typename Id>
struct ChangeLists {
  // Views of the prims the devices do not hold yet, whole.
  std::vector<View> added;
  // Views of the prims the devices hold, which replace what they hold.
  std::vector<View> updated;
  // The ids of the prims the devices drop, freed for a later commit.
  std::vector<Id> removed;
};

// Builds the change set of a commit: views of the host copies it is given,
// which must outlive it, under the ids the commit gives them, and the
// arrays of views they need, which it owns. A material or a light refers to
// its textures by the ids `textures` gives them, which must hold them when
// it is added or updated.
class ChangeSetBuilder {
 public:
  explicit ChangeSetBuilder(const HeldTextures& textures UMBRA_LIFETIMEBOUND)
      : textures_(&textures) {}
  ChangeSetBuilder(const ChangeSetBuilder&) = delete;
  ChangeSetBuilder& operator=(const ChangeSetBuilder&) = delete;
  ChangeSetBuilder(ChangeSetBuilder&&) = delete;
  ChangeSetBuilder& operator=(ChangeSetBuilder&&) = delete;
  ~ChangeSetBuilder() = default;

  // Adds the texture `texture` under `prim_id`: its file and color space,
  // which each device reads itself. A texture is never updated: one of
  // another file or color space is another texture.
  void AddTexture(device::TextureId prim_id,
                  const host::Texture& texture UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // Removes the texture `prim_id`, which no material or light reads now.
  void RemoveTexture(device::TextureId prim_id);

  // Adds or updates the camera `camera` under `prim_id`, whole, or removes
  // the camera `prim_id`.
  void AddCamera(device::CameraId prim_id,
                 const host::Camera& camera UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateCamera(device::CameraId prim_id,
                    const host::Camera& camera UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveCamera(device::CameraId prim_id);

  // The view of `camera`, as the change set gives it, with id `prim_id`.
  [[nodiscard]] static device::Camera CameraOf(
      device::CameraId prim_id, const host::Camera& camera UMBRA_LIFETIMEBOUND);

  // Adds or updates the material `network` under `prim_id`, whole, its
  // textures by their ids in the held textures, or removes the material
  // `prim_id`.
  void AddMaterial(device::MaterialId prim_id,
                   const host::MaterialNetwork& network
                       UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateMaterial(device::MaterialId prim_id,
                      const host::MaterialNetwork& network
                          UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveMaterial(device::MaterialId prim_id);

  // Adds `light`, which has an instance or more, under `prim_id`; updates
  // it, whole; or removes the light `prim_id`. Its textures go by their ids
  // in the held textures.
  void AddLight(device::LightId prim_id,
                const host::Light& light UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateLight(device::LightId prim_id,
                   const host::Light& light UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveLight(device::LightId prim_id);

  // Adds `mesh`, with its `instances`, as the prototype `prim_id`, every
  // member of it given.
  void AddPrototype(device::PrototypeId prim_id,
                    const host::Mesh& mesh UMBRA_LIFETIME_CAPTURE_BY_THIS,
                    std::span<const host::Instance> instances
                        UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // Updates the members of `mesh`, and its `instances`, that `changes`
  // names; the view leaves the others empty, and the device keeps what it
  // holds of them (host::MeshMemberFlags groups the members).
  void UpdatePrototype(device::PrototypeId prim_id,
                       const host::Mesh& mesh UMBRA_LIFETIME_CAPTURE_BY_THIS,
                       std::span<const host::Instance> instances
                           UMBRA_LIFETIME_CAPTURE_BY_THIS,
                       device::ChangeFlags changes);
  // Removes the prototype `prim_id`, with its instances.
  void RemovePrototype(device::PrototypeId prim_id);

  // The change set, with the id counts `ids`, valid while the builder and
  // the host copies live.
  [[nodiscard]] device::ChangeSet Build(const device::IdCounts& ids) const
      UMBRA_LIFETIMEBOUND;

 private:
  // The arrays of views the builder keeps, one list of each type: views
  // that point into no host copy, such as the instances of a prototype.
  template <typename... Ts>
  using KeptArrays = std::tuple<std::vector<std::vector<Ts>>...>;

  // `items`, kept until the builder is destroyed: moving an array keeps its
  // storage where it is.
  template <typename T>
  std::span<const T> Keep(std::vector<T> items) {
    auto& arrays = std::get<std::vector<std::vector<T>>>(kept_);
    arrays.push_back(std::move(items));
    return arrays.back();
  }

  // The id of `texture`, which `textures_` holds.
  [[nodiscard]] device::TextureId TextureIdOf(
      const host::Texture& texture) const;
  // The id of `texture`, if any.
  [[nodiscard]] std::optional<device::TextureId> TextureIdOf(
      const std::optional<host::Texture>& texture) const;
  // The view of `primvar`: its numbers as floats or integers, the other
  // span empty.
  [[nodiscard]] static device::Primvar PrimvarOf(
      const host::Primvar& primvar UMBRA_LIFETIMEBOUND);
  // The views of the motion samples of points `samples`.
  std::span<const std::span<const device::Float3>> PointsOf(
      const std::vector<host::HostBuffer<device::Float3>>& samples
          UMBRA_LIFETIMEBOUND);
  // The views of `primvars`, kept; empty for none, which keeps nothing.
  std::span<const device::Primvar> PrimvarsOf(
      const std::vector<host::Primvar>& primvars UMBRA_LIFETIMEBOUND);
  // The views of `instances`, of prototypes or of lights, with their
  // primvars, kept.
  template <typename Space>
  std::span<const device::Placement<Space>> InstancesOf(
      std::span<const host::Placement<Space>> instances UMBRA_LIFETIMEBOUND);
  // The view of a parameter's `value`: a string as a string_view, a texture
  // as its id, an array of numbers as a span, a list of strings as kept
  // string_views, and any other value as it is.
  device::ParameterValue ValueOf(
      const host::ParameterValue& value UMBRA_LIFETIMEBOUND);
  // The view of `node`, its parameters and connections kept.
  device::MaterialNode NodeOf(
      const host::MaterialNode& node UMBRA_LIFETIMEBOUND);
  // The view of a light's `shape`, its textures as their ids.
  device::Light::Shape ShapeOf(
      const host::Light::Shape& shape UMBRA_LIFETIMEBOUND);
  // The view of the material `network`, with id `prim_id`, its nodes kept.
  device::MaterialNetwork MaterialOf(device::MaterialId prim_id,
                                     const host::MaterialNetwork& network
                                         UMBRA_LIFETIMEBOUND);
  // The view of `light`, with id `prim_id`, its instances kept.
  device::Light LightOf(device::LightId prim_id,
                        const host::Light& light UMBRA_LIFETIMEBOUND);
  // The view of the members of `mesh` and of its `instances` that
  // `changes` names.
  device::Prototype PrototypeOf(
      device::PrototypeId prim_id, const host::Mesh& mesh UMBRA_LIFETIMEBOUND,
      std::span<const host::Instance> instances UMBRA_LIFETIMEBOUND,
      device::ChangeFlags changes);

  // The textures the devices hold, by which a texture's id is found.
  const HeldTextures* textures_;
  // Every array of views made, until the builder is destroyed.
  KeptArrays<std::span<const device::Float3>, device::Primvar, device::Instance,
             device::LightInstance, device::Parameter, device::Connection,
             device::MaterialNode, std::string_view>
      kept_;
  // The prototypes, apart from ChangeLists since an update carries its
  // change flags beside its view.
  std::vector<device::Prototype> added_prototypes_;
  std::vector<device::UpdatedPrototype> updated_prototypes_;
  std::vector<device::PrototypeId> removed_prototypes_;
  // The lights, materials, cameras and textures the change set gives.
  ChangeLists<device::Light, device::LightId> lights_;
  ChangeLists<device::MaterialNetwork, device::MaterialId> materials_;
  ChangeLists<device::Camera, device::CameraId> cameras_;
  ChangeLists<device::Texture, device::TextureId> texture_changes_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
