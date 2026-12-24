// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a light is read into its host copy, and how the light of a mesh that
// glows is read. include/umbra/render/frontend/delegate/light.h explains the
// units of light, the size that normalize divides by, and the color
// temperature.
//
// Emissive meshes. A mesh can be a light: a neon sign, or a lava field. USD
// marks it with the MeshLightAPI, which gives it the intensity, exposure, color
// and so on of any other light. The glossary calls it an emissive mesh. It
// stays a mesh, so MeshPrim syncs it, and only its emission is read here
// (ReadMeshLight). The host copy holds that emission, for every instance of the
// mesh. The devices take it, and do not render it: the mesh looks like any
// other, and lights nothing (include/umbra/render/backend/light/emitter.h).
//
// A light is read in two parts, because it syncs before the shutter is known:
//
// 1. Sync reads what the scene says of the light. It keeps the scene delegate
//    that gives the values, for step 4. It reads whether the light links
//    geometry, whether it is a PortalLight, and its render tag. It converts a
//    light that is visible.
// 2. Convert first sorts out the types that umbra does not take: PluginLight,
//    and the generic lights that are not PortalLights. Then it reads the shape,
//    with its lengths in meters and its angles in radians. UsdLux gives angles
//    in degrees. It finds the texture's file and the file's color space.
// 3. A light that is not a portal also has:
//    a. its emission: intensity, exposure, normalize, color temperature, and
//       the color, converted into ACEScg;
//    b. its shaping: the cone, clamped to 0 to 180°, and the IES profile with
//       its TILT data;
//    c. a note for each control that umbra does not take.
// 4. Place runs once the settings have chosen the shutter and the purposes. It
//    hides a light whose render tag they leave out. It samples the transform of
//    each instance over the shutter, and gives each instance the tilt factor
//    for how far it is tilted at the frame.
// 5. FreeHostCopy empties the host copy after the commit. When a later commit
//    needs a light that did not change, ReadAgain reads it again.
//
// The color spaces come from another place than the values. The scene delegate
// has no function for them, so they are read from the terminal scene index
// (src/render/frontend/delegate/scene_index.h). A light has a small material
// network there, with one node, whose inputs carry their color spaces.

#include "umbra/render/frontend/delegate/light.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/lightSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/schemaTypeDefs.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <array>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "asset.h"
#include "color_space.h"
#include "ies_profile.h"
#include "scene_index.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/delegate/instancer.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/motion.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/ies/ies_tilt.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

using ::umbra::base::core::Error;

// Whether the light `prim` links geometry (see LightLinking). hdsi's light
// linking scene index replaces each non-default collection with a category
// token in the light schema. It leaves the token empty for the default
// collection.
LightLinking LinkingOf(const pxr::HdContainerDataSourceHandle& prim) {
  const pxr::HdContainerDataSourceHandle light =
      pxr::HdLightSchema::GetFromParent(prim).GetContainer();
  if (light == nullptr) {
    return LightLinking::kNone;
  }
  const std::array<pxr::TfToken, 2> links = {
      pxr::HdTokens->lightLink,
      pxr::HdTokens->shadowLink,
  };
  const bool linked = std::ranges::any_of(links, [&](const pxr::TfToken& link) {
    const auto category =
        pxr::HdTypedSampledDataSource<pxr::TfToken>::Cast(light->Get(link));
    return category != nullptr && !category->GetTypedValue(0.0F).IsEmpty();
  });
  return linked ? LightLinking::kLinked : LightLinking::kNone;
}

// Returns the first node of the light's material network, or an empty
// schema when it has none. The node is UsdLux's shader. Its parameters
// carry the color spaces of the light's inputs.
pxr::HdMaterialNodeSchema LightNode(
    const pxr::HdContainerDataSourceHandle& prim) {
  const pxr::HdMaterialNodeContainerSchema nodes =
      pxr::HdMaterialSchema::GetFromParent(prim)
          .GetMaterialNetwork()
          .GetNodes();
  const pxr::TfTokenVector names = nodes.GetNames();
  if (names.empty()) {
    return {nullptr};
  }
  return nodes.Get(names.front());
}

// The identifier of the shader of a PortalLight.
constexpr std::string_view kPortalLight = "PortalLight";

// Returns the identifier of the light's shader, such as "PortalLight", or
// empty.
std::string ShaderId(const pxr::HdContainerDataSourceHandle& prim) {
  const pxr::HdTokenDataSourceHandle identifier =
      LightNode(prim).GetNodeIdentifier();
  return identifier == nullptr ? std::string()
                               : identifier->GetTypedValue(0.0F).GetString();
}

// Returns the UsdLux type of a light that umbra does not take, from its
// sprim type `type` and its shader `shader_id`. Empty for a light umbra
// takes.
std::string UnsupportedType(const pxr::TfToken& type,
                            const std::string& shader_id) {
  if (type == pxr::HdPrimTypeTokens->pluginLight) {
    return "PluginLight";
  }
  if (type == pxr::HdPrimTypeTokens->light && shader_id != kPortalLight) {
    // Hydra gives PortalLights and GeometryLights as generic lights.
    return shader_id.empty() ? "generic light" : shader_id;
  }
  return {};
}

// The parameters of one light, as Hydra gives them. The scene delegate
// gives the values, and the light's data source the color spaces. A Params
// lives for one read, within the lifetime of what it points to.
class Params {
 public:
  // Reads the light `prim_id` from `delegate`. `prim` is the light's data
  // source in the terminal scene index.
  Params(pxr::HdSceneDelegate& delegate UMBRA_LIFETIMEBOUND,
         const pxr::SdfPath& prim_id UMBRA_LIFETIMEBOUND,
         pxr::HdContainerDataSourceHandle prim)
      : delegate_(&delegate), prim_id_(&prim_id), prim_(std::move(prim)) {}

  // Returns the raw value of the parameter `name`. Empty when the parameter
  // is not authored and has no fallback.
  [[nodiscard]] pxr::VtValue Value(const pxr::TfToken& name) const {
    return delegate_->GetLightParamValue(*prim_id_, name);
  }

  // Returns the value of `name` as a T. Returns `fallback` when the value's
  // type does not cast to T. A double casts to a float, but a token does
  // not.
  template <typename T>
  [[nodiscard]] T Get(const pxr::TfToken& name, const T& fallback) const {
    const pxr::VtValue value = pxr::VtValue::Cast<T>(Value(name));
    return value.IsHolding<T>() ? value.UncheckedGet<T>() : fallback;
  }

  // Returns the value of the flag `name`, or none when it has no bool
  // value.
  [[nodiscard]] std::optional<bool> Flag(const pxr::TfToken& name) const {
    const pxr::VtValue value = pxr::VtValue::Cast<bool>(Value(name));
    return value.IsHolding<bool>() ? std::optional(value.UncheckedGet<bool>())
                                   : std::nullopt;
  }

  // Returns the color space authored on the input `name`, or empty. It is
  // the colorSpace metadata on inputs:color or inputs:texture:file.
  [[nodiscard]] pxr::TfToken ColorSpace(const pxr::TfToken& name) const {
    const pxr::HdTokenDataSourceHandle space =
        LightNode(prim_).GetParameters().Get(name).GetColorSpace();
    return space == nullptr ? pxr::TfToken() : space->GetTypedValue(0.0F);
  }

 private:
  // Hydra's scene delegate, not owned.
  pxr::HdSceneDelegate* delegate_;
  // The light's path, not owned.
  const pxr::SdfPath* prim_id_;
  // The light's data source, shared with the scene index.
  pxr::HdContainerDataSourceHandle prim_;
};

// Returns the mapping of a dome's texture onto directions, from its
// textureFormat token. The mapping is latitude-longitude, a mirrored ball,
// an angular map or a vertical cross of cube faces. "automatic" and any
// unknown token give kAutomatic. UsdLux then finds the layout from the file
// itself.
scene::DomeTextureFormat DomeFormat(const pxr::TfToken& format) {
  using enum scene::DomeTextureFormat;
  static const std::array<std::pair<pxr::TfToken, scene::DomeTextureFormat>, 4>
      kFormats = {
          {
              {pxr::TfToken("latlong"), kLatlong},
              {pxr::TfToken("mirroredBall"), kMirroredBall},
              {pxr::TfToken("angular"), kAngular},
              {pxr::TfToken("cubeMapVerticalCross"), kCubeMapVerticalCross},
          },
  };
  for (const auto& [token, value] : kFormats) {
    if (token == format) {
      return value;
    }
  }
  return kAutomatic;
}

// The half-angle of a cone that shapes nothing. Half a turn covers the
// whole sphere of directions.
constexpr base::quantity::Radians<double> kNoCone(std::numbers::pi);

// Reads one light into its host copy. It notes what the light authors that
// umbra does not take.
class Reader {
 public:
  // Reads the light at `prim_id` from `params`, and appends to `notes`.
  // `meters_per_unit` scales the light's lengths into meters.
  Reader(const Params& params UMBRA_LIFETIMEBOUND, pxr::SdfPath prim_id,
         MetersPerUnit meters_per_unit,
         std::vector<LightNote>& notes UMBRA_LIFETIMEBOUND)
      : params_(&params),
        prim_id_(std::move(prim_id)),
        meters_per_unit_(meters_per_unit),
        notes_(&notes) {}

  // Reads the shape of a light of the sprim type `type`. Notes a texture
  // that is not read. Returns none for an unknown type.
  std::optional<scene::Light::Shape> Shape(const pxr::TfToken& type);
  // Reads the emission into `emitter`, a light or a mesh's emission. The
  // emission is intensity, exposure, normalization, color and color
  // temperature.
  template <typename Emitter>
  void ReadEmission(Emitter& emitter);
  // Reads the cone and the IES profile into `light`. Notes the light's
  // filters.
  void ReadShaping(scene::Light& light);
  // Notes the controls umbra does not take
  // (docs/adr/0010-lights-are-physical.md).
  void NoteArtisticControls();

  // Takes the error that stops the render, if the read met one. The error
  // is a texture inside a package, which ResolveAsset fails on.
  [[nodiscard]] std::optional<Error> TakeFatal() { return std::move(fatal_); }

 private:
  // Reads the length `name` in the stage's units, and converts it into
  // meters. `fallback` is UsdLux's default, in the stage's units.
  [[nodiscard]] base::quantity::Meters<double> Length(const pxr::TfToken& name,
                                                      float fallback) const {
    return ToMeters(SceneUnits<float>(params_->Get(name, fallback)),
                    meters_per_unit_);
  }
  // Reads the angle `name` in degrees, as UsdLux authors every angle, and
  // converts it into radians. `fallback` is UsdLux's default.
  [[nodiscard]] base::quantity::Radians<double> Angle(
      const pxr::TfToken& name, base::quantity::Degrees<float> fallback) const {
    return base::quantity::ToRadians(base::quantity::Degrees<double>(
        base::quantity::Degrees<float>(params_->Get(name, fallback.Value()))));
  }
  // Reads the half-angle of the light's cone. kNoCone when the light
  // authors none.
  [[nodiscard]] base::quantity::Radians<double> ConeAngle() const {
    return Angle(pxr::HdLightTokens->shapingConeAngle,
                 base::quantity::Degrees<float>(180.0F));
  }
  // Notes `issue`, with what its warning says of it.
  void Note(LightIssue issue, std::string detail = {}) {
    notes_->push_back({.issue = issue, .detail = std::move(detail)});
  }
  // Reads the light's texture, resolved, with its color space. Returns none
  // when the light has no texture or it is not read.
  std::optional<scene::Texture> Texture();
  // Reads a dome's shape: its texture, the texture's format, and the
  // rotation from dome space to light space.
  scene::Light::Dome Dome();
  // Reads a sphere's shape: its radius, and whether it is treated as a
  // point.
  [[nodiscard]] scene::Light::Sphere Sphere() const;
  // Reads the light's IES profile. Returns none when the light has no
  // profile or it is not read.
  std::optional<scene::IesProfile> IesProfile();
  // Returns the file of the light's IES profile, empty when it has none.
  [[nodiscard]] pxr::SdfAssetPath IesFile() const {
    return params_->Get(pxr::HdLightTokens->shapingIesFile,
                        pxr::SdfAssetPath());
  }

  // The light's parameters, not owned.
  const Params* params_;
  // The light's path. Errors name it as the owner of its assets.
  pxr::SdfPath prim_id_;
  // The stage's meters per unit. 1 for a mesh light, which has no length.
  MetersPerUnit meters_per_unit_;
  // Where the notes go, not owned.
  std::vector<LightNote>* notes_;
  // The first error that stops the render, if any.
  std::optional<Error> fatal_;
};

scene::Light::Sphere Reader::Sphere() const {
  // UsdLux's treatAsPoint is not one of Hydra's light tokens.
  static const pxr::TfToken kTreatAsPoint("treatAsPoint");
  return {
      .radius = Length(pxr::HdLightTokens->radius, 0.5F),
      .kind = params_->Flag(kTreatAsPoint) == true
                  ? scene::SphereKind::kPoint
                  : scene::SphereKind::kSurface,
  };
}

std::optional<scene::Light::Shape> Reader::Shape(const pxr::TfToken& type) {
  const pxr::HdPrimTypeTokens_StaticTokenType& types = *pxr::HdPrimTypeTokens;
  const pxr::HdLightTokens_StaticTokenType& tokens = *pxr::HdLightTokens;
  if (type == types.sphereLight) {
    return Sphere();
  }
  if (type == types.rectLight) {
    return scene::Light::Rect{
        .width = Length(tokens.width, 1.0F),
        .height = Length(tokens.height, 1.0F),
        .texture = Texture(),
    };
  }
  if (type == types.diskLight) {
    return scene::Light::Disk{.radius = Length(tokens.radius, 0.5F)};
  }
  if (type == types.cylinderLight) {
    return scene::Light::Cylinder{
        .length = Length(tokens.length, 1.0F),
        .radius = Length(tokens.radius, 0.5F),
    };
  }
  if (type == types.distantLight) {
    // UsdLux's angle is the angular diameter. 0.53° is the sun's.
    return scene::Light::Distant{
        .angular_diameter =
            Angle(tokens.angle, base::quantity::Degrees<float>(0.53F)),
    };
  }
  if (type == types.domeLight) {
    return Dome();
  }
  if (type == types.light) {
    // A generic light that reaches its shape is a PortalLight.
    return scene::Light::Portal{
        .width = Length(tokens.width, 1.0F),
        .height = Length(tokens.height, 1.0F),
    };
  }
  return std::nullopt;
}

scene::Light::Dome Reader::Dome() {
  scene::Light::Dome dome{
      .texture = Texture(),
      .format = DomeFormat(
          params_->Get(pxr::HdLightTokens->textureFormat, pxr::TfToken())),
      .orientation = {},
      .portals = {},
  };
  // A DomeLight_1 aligns its pole as its poleAxis says. "scene" means the
  // stage's up axis. A DomeLight's pole is +Y.
  const pxr::VtValue offset = params_->Value(pxr::HdLightTokens->domeOffset);
  if (offset.IsHolding<pxr::GfMatrix4d>()) {
    dome.orientation = TransformOf<base::math::Dome, base::math::Light>(
        offset.UncheckedGet<pxr::GfMatrix4d>());
  }
  return dome;
}

std::optional<scene::Texture> Reader::Texture() {
  const pxr::TfToken& name = pxr::HdLightTokens->textureFile;
  const auto asset = params_->Get(name, pxr::SdfAssetPath());
  if (asset.GetAssetPath().empty()) {
    return std::nullopt;
  }
  // Fails only on a texture inside a package, which stops the render. A
  // file of none is one that does not resolve.
  auto file = ResolveAsset(asset, prim_id_);
  if (!file.has_value()) {
    if (!fatal_.has_value()) {
      fatal_ = std::move(file.error());
    }
    return std::nullopt;
  }
  if (!file->has_value()) {
    Note(LightIssue::kTextureNotRead,
         std::format("{} does not resolve", asset.GetAssetPath()));
    return std::nullopt;
  }
  // An emitter's texels are radiance. With no color space authored, or
  // auto, an sRGB file is sRGB. Any other file is scene-linear, never raw.
  pxr::TfToken authored = params_->ColorSpace(name);
  if (authored == "auto") {
    authored = pxr::TfToken();
  }
  auto color_space = TextureColorSpace(
      authored, **file, IsSrgb(**file) ? "sRGB" : kDefaultColorSpace);
  if (!color_space.has_value()) {
    Note(LightIssue::kTextureNotRead,
         std::format("{}: {}", asset.GetAssetPath(), color_space.error()));
    return std::nullopt;
  }
  return scene::Texture{
      .file = std::move(**file),
      .color_space = std::move(*color_space),
  };
}

template <typename Emitter>
void Reader::ReadEmission(Emitter& emitter) {
  const pxr::HdLightTokens_StaticTokenType& tokens = *pxr::HdLightTokens;
  // The scalars are kept as authored. The size factor of normalize depends
  // on each instance's transform (see light.h).
  // UsdLux authors the intensity in nits and the exposure in stops. Here
  // Hydra's numbers become typed.
  emitter.intensity = base::quantity::Nits<float>(
      params_->Get(tokens.intensity, emitter.intensity.Value()));
  emitter.exposure = base::quantity::Stops<float>(
      params_->Get(tokens.exposure, emitter.exposure.Value()));
  emitter.normalization = params_->Flag(tokens.normalize) == true
                              ? scene::Normalization::kNormalized
                              : scene::Normalization::kUnnormalized;
  const pxr::GfVec3f color =
      params_->Get(tokens.color, pxr::GfVec3f(1.0F, 1.0F, 1.0F));
  // OCIO converts the color in place, from the color space authored on
  // inputs:color. On failure, the emitter keeps its default white.
  std::array<float, 3> rgb = {color.x, color.y, color.z};
  if (auto converted =
          ConvertColorToAcescg(params_->ColorSpace(tokens.color), rgb);
      converted.has_value()) {
    emitter.color.rgb = rgb;
  } else {
    Note(LightIssue::kColorNotConverted,
         std::string(converted.error().message()));
  }
  if (params_->Flag(tokens.enableColorTemperature) != true) {
    return;
  }
  // Any temperature above 0 K is kept. UsdLux's 1000 to 10000 K is no
  // limit of a blackbody's.
  // UsdLux authors the temperature in kelvins. Here Hydra's number becomes
  // typed.
  const float kelvin = params_->Get(tokens.colorTemperature, 6500.0F);
  if (kelvin > 0.0F) {
    emitter.color_temperature = base::quantity::Kelvins<float>(kelvin);
  } else {
    Note(LightIssue::kNonPositiveTemperature, std::format("{} K", kelvin));
  }
}

void Reader::ReadShaping(scene::Light& light) {
  // Without ShapingAPI, a light has no cone: a half-angle of half a turn.
  light.cone_angle = base::quantity::Radians<float>(
      std::clamp(ConeAngle(), base::quantity::Radians<double>(), kNoCone));
  if (!params_->Get(pxr::HdTokens->filters, pxr::SdfPathVector()).empty()) {
    Note(LightIssue::kFilters);
  }
  light.ies_profile = IesProfile();
}

std::optional<scene::IesProfile> Reader::IesProfile() {
  const pxr::HdLightTokens_StaticTokenType& tokens = *pxr::HdLightTokens;
  const pxr::SdfAssetPath asset = IesFile();
  // Unlike a texture, a profile may be inside a package. Ar reads it from
  // the path Ar resolved, not as a file on disk.
  if (asset.GetAssetPath().empty()) {
    return std::nullopt;
  }
  if (asset.GetResolvedPath().empty()) {
    Note(LightIssue::kIesProfileNotRead,
         std::format("{} does not resolve", asset.GetAssetPath()));
    return std::nullopt;
  }
  auto read = ReadIesProfile(asset.GetResolvedPath());
  if (!read.has_value()) {
    Note(LightIssue::kIesProfileNotRead,
         std::format("{}: {}", asset.GetAssetPath(), read.error()));
    return std::nullopt;
  }
  if (!read->tilt_not_read.empty()) {
    Note(LightIssue::kIesTiltNotRead,
         std::format("{}: {}", asset.GetAssetPath(), read->tilt_not_read));
  }
  // The profile is read unnormalized. shaping:ies:normalize only marks it,
  // since the candelas are held as measured either way.
  scene::IesProfile& profile = read->profile;
  profile.normalization = params_->Flag(tokens.shapingIesNormalize) == true
                              ? scene::Normalization::kNormalized
                              : scene::Normalization::kUnnormalized;
  return std::move(profile);
}

void Reader::NoteArtisticControls() {
  const pxr::HdLightTokens_StaticTokenType& tokens = *pxr::HdLightTokens;
  if (params_->Get(tokens.diffuse, 1.0F) != 1.0F ||
      params_->Get(tokens.specular, 1.0F) != 1.0F) {
    Note(LightIssue::kDiffuseSpecular);
  }
  if (params_->Get(tokens.shapingFocus, 0.0F) != 0.0F) {
    Note(LightIssue::kFocus);
  }
  // Softness has no effect without a cone.
  if (params_->Get(tokens.shapingConeSoftness, 0.0F) != 0.0F &&
      ConeAngle() < kNoCone) {
    Note(LightIssue::kConeSoftness);
  }
  // The angle scale has no effect without a profile.
  if (params_->Get(tokens.shapingIesAngleScale, 0.0F) != 0.0F &&
      !IesFile().GetAssetPath().empty()) {
    Note(LightIssue::kIesAngleScale);
  }
  // Each comparison is against ShadowAPI's default. Any other value turns
  // off, tints or fades the light's shadows.
  const pxr::GfVec3f black(0.0F);
  if (params_->Flag(tokens.shadowEnable) == false ||
      params_->Get(tokens.shadowColor, black) != black ||
      params_->Get(tokens.shadowDistance, -1.0F) != -1.0F ||
      params_->Get(tokens.shadowFalloff, -1.0F) != -1.0F ||
      params_->Get(tokens.shadowFalloffGamma, 1.0F) != 1.0F) {
    Note(LightIssue::kShadowControls);
  }
}

}  // namespace

const pxr::TfTokenVector& LightPrimTypes() {
  static const pxr::TfTokenVector kTypes = {
      pxr::HdPrimTypeTokens->sphereLight,  pxr::HdPrimTypeTokens->rectLight,
      pxr::HdPrimTypeTokens->diskLight,    pxr::HdPrimTypeTokens->cylinderLight,
      pxr::HdPrimTypeTokens->distantLight, pxr::HdPrimTypeTokens->domeLight,
      pxr::HdPrimTypeTokens->light,        pxr::HdPrimTypeTokens->pluginLight,
  };
  return kTypes;
}

namespace {

// Returns the tilt factor of each of `instances`, sampled over `shutter`.
// The light's IES profile is `profile`, and the stage's up axis is
// `up_axis`. Each factor is 1 when the profile has no TILT data.
scene::HostBuffer<float> TiltFactors(
    std::span<const FlatInstance<base::math::Light>> instances,
    const std::optional<scene::IesProfile>& profile,
    const scene::Shutter& shutter, ies::UpAxis up_axis) {
  scene::HostBuffer<float> factors;
  if (!profile.has_value() || !profile->tilt.has_value()) {
    factors.assign(instances.size(), 1.0F);
    return factors;
  }
  // The inclination is taken at the frame, not per motion sample. A
  // profile's tilt factor scales the instance's emission for the whole
  // shutter.
  factors.reserve(instances.size());
  for (const FlatInstance<base::math::Light>& instance : instances) {
    factors.push_back(ies::IesTiltFactor(
        *profile->tilt,
        ies::IesInclination(TransformAtFrame(instance.transforms, shutter),
                            up_axis)));
  }
  return factors;
}

// Whether the mesh at `prim_id` is a mesh light: an emissive mesh whose
// emission UsdLux's MeshLightAPI authors.
bool IsMeshLight(pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id) {
  const pxr::HdContainerDataSourceHandle light =
      pxr::HdLightSchema::GetFromParent(PrimDataSource(delegate, prim_id))
          .GetContainer();
  if (light == nullptr) {
    return false;
  }
  const pxr::HdBoolDataSourceHandle is_light =
      pxr::HdBoolDataSource::Cast(light->Get(pxr::HdTokens->isLight));
  return is_light != nullptr && is_light->GetTypedValue(0.0F);
}

}  // namespace

std::optional<scene::Emission> ReadMeshLight(pxr::HdSceneDelegate& delegate,
                                             const pxr::SdfPath& prim_id,
                                             std::vector<LightNote>& notes) {
  if (!IsMeshLight(delegate, prim_id)) {
    return std::nullopt;
  }
  const Params params(delegate, prim_id, PrimDataSource(delegate, prim_id));
  // The emission has no length, so the scale of meters is never read.
  Reader reader(params, prim_id, MetersPerUnit(1.0), notes);
  scene::Emission emission;
  reader.ReadEmission(emission);
  reader.NoteArtisticControls();
  return emission;
}

LightPrim::LightPrim(pxr::TfToken type_id, const pxr::SdfPath& prim_id,
                     SyncCounter* UMBRA_NULLABLE counter,
                     MetersPerUnit meters_per_unit, ies::UpAxis up_axis)
    : pxr::HdLight(prim_id),
      type_(std::move(type_id)),
      counter_(counter),
      meters_per_unit_(meters_per_unit),
      up_axis_(up_axis) {}

pxr::HdDirtyBits LightPrim::GetInitialDirtyBitsMask() const {
  return pxr::HdLight::AllDirty;
}

void LightPrim::Sync(pxr::HdSceneDelegate* scene_delegate,
                     pxr::HdRenderParam* UMBRA_NULLABLE /*render_param*/,
                     pxr::HdDirtyBits* dirty_bits) {
  const SyncTimer timer(counter_, contract::metric::PrimType::kLight);
  // A fallback prim reads nothing.
  if (counter_ == nullptr) {
    *dirty_bits = pxr::HdLight::Clean;
    return;
  }
  // Brings the instancer up to date first, so Place reads its instances as
  // they are now.
  _UpdateInstancer(scene_delegate, dirty_bits);
  *dirty_bits = pxr::HdLight::Clean;
  delegate_ = scene_delegate;
  Read(*scene_delegate);
  counter_->Add();
  if (state_ == LightState::kConverted) {
    UMBRA_LOG_TRACE(kUsd, "synced {} ({} light)", GetId().GetString(),
                    contract::prim::kLightShapeNames.at(light_.shape.index()));
  } else {
    UMBRA_LOG_TRACE(kUsd, "synced {}", GetId().GetString());
  }
}

void LightPrim::Read(pxr::HdSceneDelegate& delegate) {
  // Every read starts from nothing. What the previous sync read is gone.
  changed_ = Changed::kYes;
  state_ = LightState::kHidden;
  instance_count_ = contract::prim::InstanceCount();
  notes_.clear();
  fatal_.reset();
  portals_.clear();
  light_ = {};
  const pxr::HdContainerDataSourceHandle prim =
      PrimDataSource(delegate, GetId());
  linking_ = LinkingOf(prim);
  role_ =
      type_ == pxr::HdPrimTypeTokens->light && ShaderId(prim) == kPortalLight
          ? Role::kPortal
          : Role::kEmitter;
  render_tag_ = delegate.GetRenderTag(GetId());
  if (delegate.GetVisible(GetId())) {
    Convert(delegate);
  }
}

void LightPrim::ReadAgain(const scene::Shutter& shutter,
                          const pxr::TfTokenVector& render_tags) {
  // A light that synced already holds its host copy. A light that never
  // synced has no delegate to read from.
  if (delegate_ == nullptr || IsChanged()) {
    return;
  }
  Read(*delegate_);
  Place(shutter, render_tags);
  UMBRA_LOG_TRACE(kUsd, "read {} again", GetId().GetString());
}

void LightPrim::Convert(pxr::HdSceneDelegate& delegate) {
  const pxr::HdContainerDataSourceHandle prim =
      PrimDataSource(delegate, GetId());
  unsupported_type_ = UnsupportedType(type_, ShaderId(prim));
  if (!unsupported_type_.empty()) {
    state_ = LightState::kUnsupported;
    return;
  }
  const Params params(delegate, GetId(), prim);
  Reader reader(params, GetId(), meters_per_unit_, notes_);
  std::optional<scene::Light::Shape> shape = reader.Shape(type_);
  if (!shape.has_value()) {
    return;
  }
  light_.path = GetId().GetString();
  light_.shape = std::move(*shape);
  state_ = LightState::kConverted;
  if (IsPortal()) {
    // A portal emits nothing, so it keeps the default emission.
    return;
  }
  if (type_ == pxr::HdPrimTypeTokens->domeLight) {
    portals_ = params.Get(pxr::HdTokens->portals, pxr::SdfPathVector());
  }
  reader.ReadEmission(light_);
  reader.ReadShaping(light_);
  reader.NoteArtisticControls();
  fatal_ = reader.TakeFatal();
}

void LightPrim::Place(const scene::Shutter& shutter,
                      const pxr::TfTokenVector& render_tags) {
  if (state_ == LightState::kHidden || delegate_ == nullptr) {
    return;
  }
  if (std::ranges::find(render_tags, render_tag_) == render_tags.end()) {
    state_ = LightState::kHidden;
    instance_count_ = contract::prim::InstanceCount();
    return;
  }
  // An unsupported light is only counted. It places no instances.
  if (state_ != LightState::kConverted) {
    return;
  }
  const Placement<base::math::Light> placement =
      PlaceInstances<base::math::Light>(*delegate_, GetId(), GetInstancerId(),
                                        shutter);
  motion_outcome_ = placement.outcome;
  instance_count_ = contract::prim::InstanceCount(placement.instances.size());
  // A light's instances carry no primvars, because nothing on a light reads
  // them.
  light_.instances = HostInstances<base::math::Light>(
      placement.instances, meters_per_unit_, KeepPrimvars::kNo);
  light_.tilt_factors =
      TiltFactors(placement.instances, light_.ies_profile, shutter, up_axis_);
  if (light_.ies_profile.has_value() && light_.ies_profile->tilt.has_value()) {
    UMBRA_LOG_TRACE(kUsd, "placed {} with the tilt factors {}",
                    GetId().GetString(), light_.tilt_factors);
  }
}

void LightPrim::AssignPortals(std::span<const contract::prim::LightId> ids) {
  if (auto* const dome = std::get_if<scene::Light::Dome>(&light_.shape)) {
    dome->portals.assign(ids.begin(), ids.end());
  }
}

void LightPrim::FreeHostCopy() {
  light_ = {};
  changed_ = Changed::kNo;
}

}  // namespace umbra::render::frontend::delegate
