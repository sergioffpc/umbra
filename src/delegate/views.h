// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set of a commit, as views of the host copies
// (docs/adr/0013-devices-render-from-their-own-memory.md). The builder turns
// the host copies that the prims synced into the plain data that every
// device commits.
//
// A device receives a host copy as a view. A view is spans and string_views
// into the host copy's arrays, with the ids that the commit assigns. A view
// owns nothing. So the device copies what it needs into its own memory, and
// the GPU module never holds a C++ container of the delegate's. See
// src/delegate/host_copy.h.
//
// Some views need arrays of views, such as the instances of a prototype or
// the nodes of a material. Those arrays have no host copy to point into. The
// builder makes and keeps them. So the change set lives exactly as long as
// the builder and the host copies.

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
  // color space, and each device reads the file itself. A texture is never
  // updated. A texture of another file or color space is another texture.
  void AddTexture(device::TextureId prim_id,
                  const host::Texture& texture UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // Removes the texture `prim_id`, which no material or light reads any more.
  void RemoveTexture(device::TextureId prim_id);

  // Adds or updates the whole camera `camera` under `prim_id`, or removes the
  // camera `prim_id`.
  void AddCamera(device::CameraId prim_id,
                 const host::Camera& camera UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateCamera(device::CameraId prim_id,
                    const host::Camera& camera UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveCamera(device::CameraId prim_id);

  // The view of `camera` with id `prim_id`, as the change set gives it.
  [[nodiscard]] static device::Camera CameraOf(
      device::CameraId prim_id, const host::Camera& camera UMBRA_LIFETIMEBOUND);

  // Adds or updates the whole material `network` under `prim_id`, or
  // removes the material `prim_id`. The material names its textures by their
  // ids in the held textures.
  void AddMaterial(device::MaterialId prim_id,
                   const host::MaterialNetwork& network
                       UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateMaterial(device::MaterialId prim_id,
                      const host::MaterialNetwork& network
                          UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveMaterial(device::MaterialId prim_id);

  // Adds or updates the whole `light` under `prim_id`, or removes the light
  // `prim_id`. The light has at least one instance. It names its textures by
  // their ids in the held textures.
  void AddLight(device::LightId prim_id,
                const host::Light& light UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void UpdateLight(device::LightId prim_id,
                   const host::Light& light UMBRA_LIFETIME_CAPTURE_BY_THIS);
  void RemoveLight(device::LightId prim_id);

  // Adds `mesh`, with its `instances`, as the prototype `prim_id`. The view
  // gives every member of the mesh.
  void AddPrototype(device::PrototypeId prim_id,
                    const host::Mesh& mesh UMBRA_LIFETIME_CAPTURE_BY_THIS,
                    std::span<const host::Instance> instances
                        UMBRA_LIFETIME_CAPTURE_BY_THIS);
  // Updates the members of `mesh`, and its `instances`, that `changes`
  // names. The view leaves the other members empty, and the device keeps
  // what it holds of them. host::MeshMemberFlags groups the members.
  void UpdatePrototype(device::PrototypeId prim_id,
                       const host::Mesh& mesh UMBRA_LIFETIME_CAPTURE_BY_THIS,
                       std::span<const host::Instance> instances
                           UMBRA_LIFETIME_CAPTURE_BY_THIS,
                       device::ChangeFlags changes);
  // Removes the prototype `prim_id`, with its instances.
  void RemovePrototype(device::PrototypeId prim_id);

  // The change set, with the id counts `ids`. It is valid while the builder
  // and the host copies live.
  [[nodiscard]] device::ChangeSet Build(const device::IdCounts& ids) const
      UMBRA_LIFETIMEBOUND;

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
  [[nodiscard]] device::TextureId TextureIdOf(
      const host::Texture& texture) const;
  // The id of `texture`, or empty with no texture.
  [[nodiscard]] std::optional<device::TextureId> TextureIdOf(
      const std::optional<host::Texture>& texture) const;
  // The view of `primvar`. Its numbers are floats or integers, and the
  // other span is empty.
  [[nodiscard]] static device::Primvar PrimvarOf(
      const host::Primvar& primvar UMBRA_LIFETIMEBOUND);
  // The views of the motion samples of points `samples`.
  std::span<const std::span<const device::Float3>> PointsOf(
      const std::vector<host::HostBuffer<device::Float3>>& samples
          UMBRA_LIFETIMEBOUND);
  // The views of `primvars`, kept. With no primvars it is empty and keeps
  // nothing.
  std::span<const device::Primvar> PrimvarsOf(
      const std::vector<host::Primvar>& primvars UMBRA_LIFETIMEBOUND);
  // The views of `instances` of prototypes or of lights, with their
  // primvars, kept.
  template <typename Space>
  std::span<const device::Placement<Space>> InstancesOf(
      std::span<const host::Placement<Space>> instances UMBRA_LIFETIMEBOUND);
  // The view of a parameter's `value`:
  // - a string as a string_view;
  // - a texture as its id;
  // - an array of numbers as a span;
  // - a list of strings as kept string_views;
  // - any other value as it is.
  device::ParameterValue ValueOf(
      const host::ParameterValue& value UMBRA_LIFETIMEBOUND);
  // The view of `node`, with its parameters and connections kept.
  device::MaterialNode NodeOf(
      const host::MaterialNode& node UMBRA_LIFETIMEBOUND);
  // The view of a light's `shape`, with its textures as their ids.
  device::Light::Shape ShapeOf(
      const host::Light::Shape& shape UMBRA_LIFETIMEBOUND);
  // The view of the material `network` with id `prim_id`, its nodes kept.
  device::MaterialNetwork MaterialOf(device::MaterialId prim_id,
                                     const host::MaterialNetwork& network
                                         UMBRA_LIFETIMEBOUND);
  // The view of `light` with id `prim_id`, its instances kept.
  device::Light LightOf(device::LightId prim_id,
                        const host::Light& light UMBRA_LIFETIMEBOUND);
  // The view of the members of `mesh` and of its `instances` that
  // `changes` names.
  device::Prototype PrototypeOf(
      device::PrototypeId prim_id, const host::Mesh& mesh UMBRA_LIFETIMEBOUND,
      std::span<const host::Instance> instances UMBRA_LIFETIMEBOUND,
      device::ChangeFlags changes);

  // The textures that the devices hold. A texture's id is found in them.
  const HeldTextures* textures_;
  // Every array of views made, until the builder is destroyed.
  KeptArrays<std::span<const device::Float3>, device::Primvar, device::Instance,
             device::LightInstance, device::Parameter, device::Connection,
             device::MaterialNode, std::string_view>
      kept_;
  // The prototypes the change set gives. They are kept apart from
  // ChangeLists, because an update carries its change flags beside its view.
  std::vector<device::Prototype> added_prototypes_;
  std::vector<device::UpdatedPrototype> updated_prototypes_;
  std::vector<device::PrototypeId> removed_prototypes_;
  // The lights, materials, cameras and textures that the change set gives.
  ChangeLists<device::Light, device::LightId> lights_;
  ChangeLists<device::MaterialNetwork, device::MaterialId> materials_;
  ChangeLists<device::Camera, device::CameraId> cameras_;
  ChangeLists<device::Texture, device::TextureId> texture_changes_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
