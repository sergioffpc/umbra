// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Syncs UsdLux lights, as Hydra gives them, into their host copies. This
// file owns the units of light: radiometry, photometry, UsdLux's emission
// and the blackbody. The sync converts each light as follows:
//
// - its shape into meters;
// - its color into ACEScg (docs/adr/0007-spectral-rendering-from-acescg.md);
// - its textures into absolute files, each with its color space;
// - its IES profile into a candela table;
// - its transform into samples over the shutter;
// - each instance's tilt factor, from the profile's TILT data at the
//   instance's inclination at the frame.
//
// The sync does not take controls without a physical counterpart. It only
// notes them (docs/adr/0010-lights-are-physical.md).
//
// Radiometry measures light as energy:
//
// - The radiant flux Φ is the power a source emits or a surface receives,
//   in watts (W).
// - The radiant intensity I = dΦ/dω is the flux that a point source sends
//   into a small solid angle dω around a direction, in W/sr.
// - The irradiance E = dΦ/dA is the flux that falls on a small area dA of
//   a surface, in W/m².
// - The radiance L is the flux carried by the rays that cross dA within
//   dω, per unit of area seen from their direction, in W/(m² sr). The
//   angle θ lies between the rays and the surface's normal:
//
//     L = d²Φ / (dA cos θ dω)
//
// Radiance is the quantity a path tracer transports. Radiance stays
// constant along a ray in a vacuum. A pixel of the film integrates the
// radiance that reaches it. Irradiance is radiance integrated over the
// hemisphere above a surface:
//
//   E = ∫ L(ω) cos θ dω
//
// Photometry measures the same quantities as the human eye perceives them.
// Each photometric quantity weights the radiometric one, per wavelength λ,
// by the CIE photopic luminous efficiency function V(λ). V is
// dimensionless, and 1 at 555 nm. For the flux:
//
//   Φ_v = K_m ∫ Φ_λ(λ) V(λ) dλ
//
// Φ_λ is the spectral flux, in W/nm. K_m = 683 lm/W is the maximum luminous
// efficacy. The SI fixes K_m by its definition of the candela at
// 540 × 10¹² Hz, about 555 nm. The photometric units are:
//
// - the lumen (lm), for luminous flux;
// - the candela (cd = lm/sr), for luminous intensity;
// - the lux (lx = lm/m²), for illuminance;
// - the nit (cd/m²), for luminance, the photometric radiance.
//
// The luminous efficacy of a spectrum, Φ_v / Φ in lm/W, is at most
// 683 lm/W. Only light at 555 nm reaches it. A spectrum spread over the
// visible range has a lower efficacy.
//
// UsdLux's emission. UsdLux states a light's emission photometrically, as a
// luminance in nits:
//
//   L = intensity · 2ᴱ · color / sizeFactor
//
// - intensity, dimensionless, is the luminance in nits of a white light of
//   exposure 0. A camera exposed at EV 0 sees a light of intensity 1,
//   head-on, as a pixel value of 1.
// - E, the exposure, in stops, scales the luminance by powers of 2.
// - color multiplies the luminance per channel, in a color space the light
//   authors. umbra converts it into ACEScg at the sync. An enabled color
//   temperature multiplies the luminance further (see below).
// - sizeFactor is 1 unless normalize is on. Then it depends on the light's
//   shape, as the next paragraphs say. A dome light ignores normalize.
//
// For an area light, the normalized sizeFactor is the world-space area A,
// in m², with the transform's scale. Area lights are spheres, rects, disks,
// cylinders and the meshes of mesh lights. Dividing by A keeps the light's
// flux the same whatever its size. A one-sided emitter of uniform luminance
// L and area A emits Φ_v = π · L · A lumens. π is ∫ cos θ dω over the
// hemisphere. So L / A gives π · intensity · 2ᴱ lumens, whatever A is.
//
// For a distant light, the normalized sizeFactor depends on its angle. The
// angle is the angular diameter in degrees. It gives a half-angle θ_max, in
// radians, clamped to [0, π]. Then sizeFactor is:
//
// - π sin²θ_max, for 0 < θ_max ≤ π/2;
// - (2 − sin²θ_max) π, beyond π/2;
// - 1, for θ_max = 0.
//
// A disk of luminance L, seen within the half-angle θ_max, gives a surface
// facing it this illuminance:
//
//   E_v = ∫ L cos θ dω = π L sin²θ_max
//
// So the normalized intensity is that illuminance, in lux, whatever the
// angle.
//
// Shaping then shapes this luminance by direction:
//
// - The cone, shaping:cone:angle, is the half-angle in degrees around the
//   light's -Z axis. The light emits nothing beyond it.
// - The IES profile's candelas scale the luminance. A normalized profile's
//   candelas are first divided by the profile's mean intensity (see
//   src/render/frontend/delegate/ies_profile.h).
// - Each instance's tilt factor scales it too (see
//   include/umbra/render/frontend/ies/ies_tilt.h).
//
// The blackbody. The color temperature T, in kelvin, names the spectrum of
// a blackbody. A blackbody is a body that emits only by its heat. Planck's
// law gives its spectral radiance, in W/(m² sr m):
//
//   B(λ, T) = (2 h c² / λ⁵) · 1 / (exp(h c / (λ k_B T)) − 1)
//
// - λ is the wavelength, in m;
// - h = 6.62607015 × 10⁻³⁴ J s is the Planck constant;
// - c = 299792458 m/s is the speed of light;
// - k_B = 1.380649 × 10⁻²³ J/K is the Boltzmann constant.
//
// Lower temperatures are redder, and higher ones bluer. A candle is near
// 1900 K. UsdLux turns T into an RGB color with a D65 white point,
// normalized so that 6500 K is white. UsdLux then multiplies the light's
// color by that RGB color.
//
// umbra departs from UsdLux here. It carries T itself, in kelvin, which
// names a blackbody's spectrum rather than an RGB color
// (docs/adr/0007-spectral-rendering-from-acescg.md). It also keeps any T
// above 0 K, where UsdLux limits T to 1000 to 10000 K.
//
// What umbra converts, and where:
//
// - The sync scales the shape's lengths into meters (see
//   include/umbra/render/frontend/delegate/meters.h).
// - The sync converts the color into ACEScg (see
//   include/umbra/base/bridge/ocio/ocio.h).
// - The host copy holds intensity, exposure, normalize and the color
//   temperature as UsdLux authors them. So does the render data (see
//   include/umbra/contract/prim/render_data.h). They stay unconverted because
//   the size factor depends on each instance's world-space transform. Each
//   is typed by its unit: nits, stops and kelvins
//   (include/umbra/base/quantity/quantity.h). Only
//   base::quantity::ToLinearScale turns the stops into the factor 2ᴱ.
// - A CPU device turns them into radiance at each commit, for the lights
//   with a shape (include/umbra/render/backend/light/emitter.h).
// - include/umbra/render/backend/spectrum/blackbody.h owns the tint of the
//   blackbody.
//
// Sources:
// - Pixar, the UsdLux schema, third_party/OpenUSD/pxr/usd/usdLux/
//   schema.usda. It documents LightAPI's inputs:intensity,
//   inputs:exposure, inputs:normalize, inputs:color and
//   inputs:colorTemperature.
// - BIPM, "The International System of Units (SI)", SI Brochure, 9th
//   edition, 2019, https://www.bipm.org/en/publications/si-brochure.
//   Section 2.2 gives the value of K_m and the constants of Planck's law.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/delegate/meters.h"
#include "umbra/render/frontend/delegate/motion_samples.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/ies/ies_tilt.h"
#include "umbra/render/frontend/scene/host_copy.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The light sprim types the delegate syncs. They are UsdLux's six kinds,
// the generic light type and the plugin light type. Of the last two, umbra
// takes only the PortalLights, and counts the others.
[[nodiscard]] const pxr::TfTokenVector& LightPrimTypes();

// What the sync of a light gave.
enum class LightState : std::uint8_t {
  // The light is invisible, of a purpose the settings do not include, or of
  // a type with no shape. Nothing is taken from it. Every light is hidden
  // until it syncs.
  kHidden,
  // The light is converted into its host copy, with its instances.
  kConverted,
  // The light is of a kind umbra does not take, such as GeometryLight or
  // PluginLight. It is only counted.
  kUnsupported,
};

// What a light authors that umbra does not take. Warnings report each
// one.
enum class LightIssue : std::uint8_t {
  // The light has light filters.
  kFilters,
  // The IES profile is not read. The file does not resolve, does not open,
  // or is not a valid profile.
  kIesProfileNotRead,
  // The TILT data of the IES profile is not read. The TILT file does not
  // resolve or does not open, or the data is not valid. The profile is
  // read without the TILT data.
  kIesTiltNotRead,
  // The light rescales the angles of its IES profile
  // (shaping:ies:angleScale).
  kIesAngleScale,
  // The light enables a color temperature that is not above 0 K. Its color
  // is used alone.
  kNonPositiveTemperature,
  // The light's diffuse or specular multiplier is not 1.
  kDiffuseSpecular,
  // The light focuses its emission (shaping:focus).
  kFocus,
  // The light softens the edge of its cone.
  kConeSoftness,
  // The light authors ShadowAPI's controls.
  kShadowControls,
  // The light's color does not convert into ACEScg, so the light is
  // white.
  kColorNotConverted,
  // The light's texture is not read. The texture does not resolve, or its
  // color space is unknown.
  kTextureNotRead,
  // The light lights no surface. No device samples a mesh light, or a light
  // of no size (include/umbra/render/backend/light/emitter.h).
  kNotSampled,
  // The light's texture is read, but the emitter leaves it out. A rect or a
  // dome emits its color evenly (include/umbra/render/backend/light/emitter.h).
  kTextureNotSampled,
  // The emitter leaves out the directions of the IES profile, and spreads
  // the profile's mean evenly (include/umbra/render/backend/light/emitter.h).
  kIesSpread,
};

// Whether a light links geometry. A light links geometry when hdsi gave its
// lightLink or its shadowLink a category. hdsi does so for any collection
// but the default one of every prim. umbra does not build linking
// (docs/adr/0041-lights-link-and-prims-choose-their-rays.md).
enum class LightLinking : std::uint8_t {
  // Neither collection has a category. The light lights every instance,
  // and every instance casts shadows from it, as umbra renders it.
  kNone,
  // A collection links some geometry. umbra still lights everything, and a
  // warning reports the light.
  kLinked,
};

// One issue of a light, with what the warning says of it.
struct LightNote {
  // What the light authors that umbra does not take.
  LightIssue issue = LightIssue::kFilters;
  // What the warning adds to the issue: the file and why it is not read,
  // the temperature in kelvin, or the conversion's error. Empty when the
  // issue says all.
  std::string detail;
};

// Reads the emission of the mesh light at `prim_id`, as a light's emission.
// The emission is the intensity, exposure, normalize, color and color
// temperature that the file description explains. The color converts into
// ACEScg. `notes` gains what the mesh light authors that umbra does not
// take (docs/adr/0010-lights-are-physical.md). Returns none when the mesh
// is not a mesh light.
[[nodiscard]] std::optional<scene::Emission> ReadMeshLight(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    std::vector<LightNote>& notes);

// A light sprim. It reads its parameters as it syncs, before the settings
// choose the shutter and the purposes. Once they have, Place samples its
// transform over the shutter, with one light for each instance of its
// instancer. It syncs again whenever it, or its instancer, changes.
class LightPrim final : public pxr::HdLight {
 public:
  // Counts each sync into `counter`. A fallback prim has a null `counter`.
  // `meters_per_unit` scales the light's lengths into meters. Its instances
  // incline from the down direction of a stage whose up axis is `up_axis`.
  LightPrim(pxr::TfToken type_id, const pxr::SdfPath& prim_id,
            SyncCounter* UMBRA_NULLABLE counter, MetersPerUnit meters_per_unit,
            ies::UpAxis up_axis);

  // Returns every bit, because a light reads all its parameters at each
  // sync.
  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  // Reads the light's parameters (HdSprim's contract). A fallback prim reads
  // nothing. Hydra syncs it without a counter, and umbra never renders it.
  void Sync(pxr::HdSceneDelegate* scene_delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // Places the synced light over `shutter`. The light is hidden when its
  // purpose's render tag is not in `render_tags`. Each instance gets the
  // tilt factor of its inclination at the frame. When the shutter does not
  // span the frame, the inclination is at the shutter's end nearest to it.
  void Place(const scene::Shutter& shutter,
             const pxr::TfTokenVector& render_tags);

  // See state_.
  [[nodiscard]] LightState state() const { return state_; }
  // The UsdLux type of a light umbra does not take, such as "PluginLight".
  [[nodiscard]] const std::string& unsupported_type() const
      UMBRA_LIFETIMEBOUND {
    return unsupported_type_;
  }
  // What the light authors that umbra does not take, once converted.
  [[nodiscard]] const std::vector<LightNote>& notes() const
      UMBRA_LIFETIMEBOUND {
    return notes_;
  }
  // Whether the light links geometry, once synced.
  [[nodiscard]] LightLinking linking() const { return linking_; }
  // The error that stops the render, such as a texture inside a package.
  [[nodiscard]] const std::optional<base::core::Error>& fatal() const
      UMBRA_LIFETIMEBOUND {
    return fatal_;
  }
  // What sampling did with the light's motion, once placed.
  [[nodiscard]] MotionOutcome motion_outcome() const { return motion_outcome_; }
  // The host copy, once placed, with one instance for each of the
  // instancer's. It has no instance when the light places none.
  [[nodiscard]] const scene::Light& light() const UMBRA_LIFETIMEBOUND {
    return light_;
  }
  // Whether the light synced since its host copy was last committed.
  [[nodiscard]] bool IsChanged() const { return changed_ == Changed::kYes; }
  // Whether the light is converted, with an instance or more, once placed.
  [[nodiscard]] bool IsPlaced() const {
    return state_ == LightState::kConverted &&
           instance_count_ > contract::prim::InstanceCount();
  }
  // Whether the light is a PortalLight, once synced, visible or not.
  [[nodiscard]] bool IsPortal() const { return role_ == Role::kPortal; }
  // The prims that a dome's portals relationship targets, once converted.
  [[nodiscard]] const pxr::SdfPathVector& portals() const UMBRA_LIFETIMEBOUND {
    return portals_;
  }
  // Reads the light again, as it last synced, and places it over
  // `shutter`. The commit calls it for a light that did not sync since its
  // host copy was last committed, because the commit needs the host copy.
  void ReadAgain(const scene::Shutter& shutter,
                 const pxr::TfTokenVector& render_tags);
  // Gives a dome's host copy the ids of its portals.
  void AssignPortals(std::span<const contract::prim::LightId> ids);
  // Frees the host copy, once committed.
  void FreeHostCopy();

 private:
  // Reads the light's parameters from `delegate`, and converts the light
  // when it is visible.
  void Read(pxr::HdSceneDelegate& delegate);
  // Converts a visible light into its host copy, or marks it unsupported.
  // The host copy holds the shape. An emitter's also holds its emission,
  // its shaping and the controls it notes.
  void Convert(pxr::HdSceneDelegate& delegate);

  // Whether the light synced since its host copy was last committed. The
  // commit takes the lights that did, and reads the others again.
  enum class Changed : std::uint8_t { kNo, kYes };
  // Whether the light emits, or is a PortalLight, which guides the domes'
  // sampling.
  enum class Role : std::uint8_t { kEmitter, kPortal };

  // The Hydra sprim type, such as sphereLight, domeLight or light. It
  // chooses the light's shape.
  pxr::TfToken type_;
  // Where the light counts its syncs. Null for a fallback prim, which reads
  // nothing.
  SyncCounter* UMBRA_NULLABLE counter_;
  // The stage's meters per unit, which turns the light's lengths into
  // meters.
  MetersPerUnit meters_per_unit_;
  // The stage's up axis. The instances' inclinations, for their tilt
  // factors, are measured from it.
  ies::UpAxis up_axis_;
  // The scene delegate the light synced with, which Place reads. It is
  // Hydra's, and lives as long as the render index.
  pxr::HdSceneDelegate* UMBRA_NULLABLE delegate_ = nullptr;
  // What the last sync gave. Place sets kHidden when it finds the purpose
  // excluded.
  LightState state_ = LightState::kHidden;
  // The render tag of the light's purpose. Place checks it against the
  // settings' purposes.
  pxr::TfToken render_tag_;
  // See unsupported_type().
  std::string unsupported_type_;
  // See notes(). Each sync clears it.
  std::vector<LightNote> notes_;
  // See linking().
  LightLinking linking_ = LightLinking::kNone;
  // See fatal().
  std::optional<base::core::Error> fatal_;
  // See motion_outcome().
  MotionOutcome motion_outcome_ = MotionOutcome::kSampled;
  // The count of instances placed at the last sync. The host copy no longer
  // holds them once committed.
  contract::prim::InstanceCount instance_count_;
  // See Changed.
  Changed changed_ = Changed::kNo;
  // See Role.
  Role role_ = Role::kEmitter;
  // See portals().
  pxr::SdfPathVector portals_;
  // See light(). Emptied once committed.
  scene::Light light_;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
