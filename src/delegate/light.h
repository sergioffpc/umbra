// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// UsdLux lights, as Hydra gives them, synced into their host copies: their
// shapes in meters, their colors in ACEScg
// (docs/adr/0007-spectral-rendering-from-acescg.md), their textures resolved
// to absolute files with their color spaces, their IES profiles read into
// candela tables, their transforms sampled over the shutter, and each
// instance's tilt factor, from its profile's TILT data at its inclination
// at the frame. The controls without a physical counterpart are not
// taken, only noted (docs/adr/0010-lights-are-physical.md). This file owns
// the units of light: radiometry, photometry, UsdLux's emission and the
// blackbody.
//
// Radiometry measures light as energy. The radiant flux Φ is the power a
// source emits or a surface receives, in watts (W). The radiant intensity
// I = dΦ/dω is the flux a point source sends into a small solid angle dω
// around a direction, in W/sr. The irradiance E = dΦ/dA is the flux that
// falls on a small area dA of a surface, in W/m². The radiance
// L = d²Φ / (dA cos θ dω) is the flux carried by the rays that cross dA
// within dω, per unit of area seen from their direction (θ is the angle
// between the rays and the surface's normal), in W/(m² sr). Radiance is
// the quantity a path tracer transports: it stays constant along a ray in
// a vacuum, and a pixel of the film integrates the radiance that reaches
// it. Irradiance is radiance integrated over the hemisphere above a
// surface, E = ∫ L(ω) cos θ dω.
//
// Photometry measures the same quantities as the human eye perceives them:
// each is the radiometric one, per wavelength λ, weighted by the CIE
// photopic luminous efficiency function V(λ) (dimensionless, 1 at 555 nm),
// Φ_v = K_m ∫ Φ_λ(λ) V(λ) dλ, with Φ_λ the spectral flux in W/nm and
// K_m = 683 lm/W the maximum luminous efficacy, fixed by the SI's
// definition of the candela at 540 × 10¹² Hz (about 555 nm). Its units are the
// lumen (lm) for luminous flux, the candela (cd = lm/sr) for luminous
// intensity, the lux (lx = lm/m²) for illuminance, and the nit (cd/m²) for
// luminance, the photometric radiance. The luminous efficacy of a spectrum, Φ_v
// / Φ in lm/W, is at most 683 lm/W, reached only by light at 555 nm; a spectrum
// spread over the visible range has a lower one.
//
// UsdLux states a light's emission photometrically, as a luminance in
// nits, L = intensity · 2ᴱ · color / sizeFactor:
//   - intensity, dimensionless, is the luminance in nits of a light whose
//     exposure is 0 and whose color is white; seen head-on by a camera
//     exposed at EV 0, a light of intensity 1 gives a pixel value of 1.
//   - E, the exposure, in stops, scales it by powers of 2.
//   - color, in a color space the light authors, multiplies it per
//     channel; umbra converts it into ACEScg at the sync. A color
//     temperature, when enabled, multiplies it further (below).
//   - sizeFactor is 1 unless normalize is on. Then it is the world-space
//     area of an area light (sphere, rect, disk, cylinder, or the mesh of
//     a mesh light), in m², transform scale included, so that the light's
//     flux does not change with its size: a one-sided emitter of uniform
//     luminance L and area A emits Φ_v = π · L · A lumens (π is ∫ cos θ dω
//     over the hemisphere), so dividing L by A leaves π · intensity ·
//     2ᴱ lumens whatever A is. For a distant light whose angle,
//     the angular diameter in degrees, gives a half-angle θ_max (radians,
//     clamped to [0, π]), it is π sin²θ_max for 0 < θ_max ≤ π/2,
//     (2 − sin²θ_max) π beyond, and 1 for θ_max = 0: a disk of luminance L
//     seen within the half-angle θ_max gives a surface facing it the
//     illuminance E_v = ∫ L cos θ dω = π L sin²θ_max, so the normalized
//     intensity is that illuminance, in lux, whatever the angle. A dome
//     light ignores normalize.
// The shaping of a light then shapes this luminance by direction: its cone
// (shaping:cone:angle, the half-angle in degrees around the light's -Z
// axis beyond which it emits nothing), and its IES profile, whose candelas
// scale the luminance, divided by the profile's mean intensity when the
// profile is normalized (see src/delegate/ies_profile.h). Each instance's
// tilt factor scales it too (see src/delegate/ies_tilt.h).
//
// The color temperature T, in kelvin, names the spectrum of a blackbody, a
// body that emits only by its heat, given by Planck's law:
//   B(λ, T) = (2 h c² / λ⁵) · 1 / (exp(h c / (λ k_B T)) − 1),
// the spectral radiance in W/(m² sr m), with λ the wavelength in m,
// h = 6.62607015 × 10⁻³⁴ J s the Planck constant, c = 299792458 m/s the
// speed of light and k_B = 1.380649 × 10⁻²³ J/K the Boltzmann constant.
// Lower temperatures are redder (a candle is near 1900 K), higher ones
// bluer. UsdLux turns T into an RGB color with a D65 white point,
// normalized so that 6500 K is white, and multiplies the light's color by
// it. umbra departs from that: it carries T itself, in kelvin, which names
// a blackbody's spectrum rather than an RGB color
// (docs/adr/0007-spectral-rendering-from-acescg.md). It also keeps any
// T above 0 K, where UsdLux limits it to 1000 to 10000 K.
//
// What umbra converts, and where: the sync scales the shape's lengths into
// meters (see src/delegate/meters.h) and converts the color into ACEScg
// (see include/umbra/ext/ocio/ocio.h); it holds intensity, exposure,
// normalize and the color temperature as UsdLux authors them, in the host
// copy and on to the render data (see include/umbra/device/render_data.h),
// since the size factor depends on each instance's world-space transform.
// A CPU device turns them into radiance at each commit, for the lights with a
// shape (include/umbra/light/emitter.h). The tint of the blackbody is owned by
// include/umbra/spectrum/blackbody.h.
//
// Sources:
// - Pixar, the UsdLux schema, third_party/OpenUSD/pxr/usd/usdLux/
//   schema.usda; the documentation of LightAPI's inputs:intensity,
//   inputs:exposure, inputs:normalize, inputs:color and
//   inputs:colorTemperature.
// - BIPM, "The International System of Units (SI)", SI Brochure, 9th
//   edition, 2019, https://www.bipm.org/en/publications/si-brochure;
//   section 2.2, the value of K_m and the constants of Planck's law.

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

#include "host_copy.h"
#include "ies_tilt.h"
#include "motion_samples.h"
#include "sync_counter.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The light sprim types the delegate syncs: UsdLux's six kinds, and the
// generic light and plugin light types, of which umbra takes only the
// PortalLights, and counts the others.
[[nodiscard]] const pxr::TfTokenVector& LightPrimTypes();

// What the sync of a light gave.
enum class LightState : std::uint8_t {
  // It is invisible, of a purpose the settings do not include, or of a
  // type with no shape: nothing is taken from it. Every light is, until it
  // syncs.
  kHidden,
  // It is converted into its host copy, with its instances.
  kConverted,
  // It is of a kind umbra does not take (GeometryLight, PluginLight): only
  // counted.
  kUnsupported,
};

// What a light authors that umbra does not take, for the warnings that
// report it.
enum class LightIssue : std::uint8_t {
  // It has light filters.
  kFilters,
  // Its IES profile is not read: the file does not resolve, cannot be
  // opened, or is not a valid profile.
  kIesProfileNotRead,
  // The TILT data of its IES profile is not read: its TILT file does not
  // resolve, cannot be opened, or its data is not valid. The profile is
  // read without it.
  kIesTiltNotRead,
  // It rescales the angles of its IES profile (shaping:ies:angleScale).
  kIesAngleScale,
  // It enables a color temperature that is not above 0 K: its color is used
  // alone.
  kNonPositiveTemperature,
  // Its diffuse or specular multiplier is not 1.
  kDiffuseSpecular,
  // It focuses its emission (shaping:focus).
  kFocus,
  // It softens the edge of its cone.
  kConeSoftness,
  // It authors ShadowAPI's controls.
  kShadowControls,
  // Its color does not convert into ACEScg: it is white.
  kColorNotConverted,
  // Its texture is not read: it does not resolve, or its color space is
  // unknown.
  kTextureNotRead,
  // It lights no surface: no device samples a light of its kind, or it has no
  // area to sample (docs/adr/
  // 0011-a-wavefront-path-tracer-with-single-source-stages.md).
  kNotSampled,
  // Its texture is read, and its light leaves it out: a rect emits its color
  // evenly (include/umbra/light/emitter.h).
  kTextureNotSampled,
  // Its light leaves out the directions of its IES profile, and spreads the
  // profile's mean evenly (include/umbra/light/emitter.h).
  kIesSpread,
};

// Whether a light links geometry: whether hdsi gave its lightLink or its
// shadowLink a category, as it does to any collection but the default one of
// every prim. umbra does not build linking yet
// (docs/adr/0041-lights-link-and-prims-choose-their-rays.md).
enum class LightLinking : std::uint8_t {
  // Neither collection has a category: the light lights, and casts shadows
  // from, every instance, as umbra renders it.
  kNone,
  // A collection links some geometry: umbra still lights everything, and
  // a warning reports the light.
  kLinked,
};

// One issue of a light, with what the warning says of it.
struct LightNote {
  // What the light authors that umbra does not take.
  LightIssue issue = LightIssue::kFilters;
  // What the warning adds to the issue: the file and why it is not read,
  // the temperature in kelvin, the conversion's error; empty when the
  // issue says all.
  std::string detail;
};

// The emission of the mesh light at `prim_id`, read as a light's
// (intensity, exposure, normalize, color and color temperature, as the
// file description gives them), its color converted into ACEScg, noting in
// `notes` what it authors that umbra does not take
// (docs/adr/0010-lights-are-physical.md); none when the mesh is not a mesh
// light.
[[nodiscard]] std::optional<host::Emission> ReadMeshLight(
    pxr::HdSceneDelegate& delegate, const pxr::SdfPath& prim_id,
    std::vector<LightNote>& notes);

// A light sprim, synced. It reads its parameters as it syncs, before the
// settings choose the shutter and the purposes, and is placed once they
// have: its transform sampled over the shutter, one light for each
// instance of its instancer. It syncs again whenever it, or its instancer,
// changes.
class LightPrim final : public pxr::HdLight {
 public:
  // Counts its sync into `counter`, unless it is a fallback prim; its lengths
  // are scaled by `meters_per_unit`, and its instances inclined from the
  // down direction of a stage whose up axis is `up_axis`.
  LightPrim(pxr::TfToken type_id, const pxr::SdfPath& prim_id,
            SyncCounter* UMBRA_NULLABLE counter, double meters_per_unit,
            UpAxis up_axis);

  // Every bit: a light reads all its parameters at each sync.
  [[nodiscard]] pxr::HdDirtyBits GetInitialDirtyBitsMask() const override;
  // Reads its parameters (HdSprim's contract), unless it is a fallback
  // prim, which Hydra syncs without a counter and umbra never renders.
  void Sync(pxr::HdSceneDelegate* scene_delegate,
            pxr::HdRenderParam* UMBRA_NULLABLE render_param,
            pxr::HdDirtyBits* dirty_bits) override;

  // Places it over `shutter`, once synced: hidden when its purpose's render
  // tag is not in `render_tags`. Each instance gets the tilt factor of its
  // inclination at the frame, or at the end of the shutter nearest to the
  // frame when the shutter does not span it.
  void Place(const host::Shutter& shutter,
             const pxr::TfTokenVector& render_tags);

  // See state_.
  [[nodiscard]] LightState state() const { return state_; }
  // The UsdLux type of a light umbra does not take ("PluginLight").
  [[nodiscard]] const std::string& unsupported_type() const
      UMBRA_LIFETIMEBOUND {
    return unsupported_type_;
  }
  // What it authors that umbra does not take, once converted.
  [[nodiscard]] const std::vector<LightNote>& notes() const
      UMBRA_LIFETIMEBOUND {
    return notes_;
  }
  // Whether it links geometry, once synced.
  [[nodiscard]] LightLinking linking() const { return linking_; }
  // The error that stops the render: a texture inside a package.
  [[nodiscard]] const std::optional<core::Error>& fatal() const
      UMBRA_LIFETIMEBOUND {
    return fatal_;
  }
  // What sampling did with its motion, once placed.
  [[nodiscard]] MotionOutcome motion_outcome() const { return motion_outcome_; }
  // Its host copy, once placed, with one instance for each of its
  // instancer's; none when it places none.
  [[nodiscard]] const host::Light& light() const UMBRA_LIFETIMEBOUND {
    return light_;
  }
  // Whether it synced since its host copy was last committed.
  [[nodiscard]] bool IsChanged() const { return changed_ == Changed::kYes; }
  // Whether it is converted, with an instance or more, once placed.
  [[nodiscard]] bool IsPlaced() const {
    return state_ == LightState::kConverted && instance_count_ > 0;
  }
  // Whether it is a PortalLight, once synced, visible or not.
  [[nodiscard]] bool IsPortal() const { return role_ == Role::kPortal; }
  // The prims its portals relationship targets, once converted: a dome's.
  [[nodiscard]] const pxr::SdfPathVector& portals() const UMBRA_LIFETIMEBOUND {
    return portals_;
  }
  // Reads it again, as it last synced, when it did not sync since its host
  // copy was last committed, and places it over `shutter`: the commit needs
  // its host copy.
  void ReadAgain(const host::Shutter& shutter,
                 const pxr::TfTokenVector& render_tags);
  // Gives its host copy, a dome's, the ids of its portals.
  void AssignPortals(std::span<const device::LightId> ids);
  // Frees its host copy, once committed.
  void FreeHostCopy();

 private:
  // Reads its parameters from `delegate`, and converts it when it is
  // visible.
  void Read(pxr::HdSceneDelegate& delegate);
  // Converts a visible light into its host copy: its shape, and for an
  // emitter its emission, shaping and the controls it notes; or marks it
  // unsupported.
  void Convert(pxr::HdSceneDelegate& delegate);

  // Whether it synced since its host copy was last committed: the commit
  // takes only the lights that did, and reads the others again.
  enum class Changed : std::uint8_t { kNo, kYes };
  // Whether it emits, or is a PortalLight, which guides the domes'
  // sampling.
  enum class Role : std::uint8_t { kEmitter, kPortal };

  // Its Hydra sprim type (sphereLight, domeLight, light, ...), which
  // chooses its shape.
  pxr::TfToken type_;
  // Where it counts its syncs; null for a fallback prim, which reads
  // nothing.
  SyncCounter* UMBRA_NULLABLE counter_;
  // The stage's meters per unit, by which its lengths become meters.
  double meters_per_unit_;
  // The stage's up axis, from which its instances' inclinations are
  // measured for their tilt factors.
  UpAxis up_axis_;
  // The scene delegate it synced with, which Place reads: Hydra's, which
  // lives as long as the render index.
  pxr::HdSceneDelegate* UMBRA_NULLABLE delegate_ = nullptr;
  // What its last sync gave; kHidden too once Place finds its purpose
  // excluded.
  LightState state_ = LightState::kHidden;
  // The render tag of its purpose, which Place checks against the
  // settings' purposes.
  pxr::TfToken render_tag_;
  // See unsupported_type().
  std::string unsupported_type_;
  // See notes(); cleared at each sync.
  std::vector<LightNote> notes_;
  // See linking().
  LightLinking linking_ = LightLinking::kNone;
  // See fatal().
  std::optional<core::Error> fatal_;
  // See motion_outcome().
  MotionOutcome motion_outcome_ = MotionOutcome::kSampled;
  // The instances it placed when it last synced, which its host copy no
  // longer holds once committed.
  std::size_t instance_count_ = 0;
  // See Changed.
  Changed changed_ = Changed::kNo;
  // See Role.
  Role role_ = Role::kEmitter;
  // See portals().
  pxr::SdfPathVector portals_;
  // See light(): emptied once committed.
  host::Light light_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END
