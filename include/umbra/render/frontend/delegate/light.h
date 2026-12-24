// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lights of a scene, and how each one is read into its host copy. This file
// owns the units that light is measured in, how a scene says how bright a light
// is, and what a blackbody is.
//
// The problem. A scene says "a lamp of intensity 3". A renderer has to turn
// that into an amount of light that arrives at each point of a table. For that
// it needs to know what the 3 measures. Is it all the light the lamp sends out,
// the light it sends one way, or how bright it looks? These are different
// quantities, and mixing them up gives an image that is wrong by a factor and
// still looks plausible.
//
// Four quantities. Each one answers a question about light:
//
//   How much light is there in all?            flux         Φ
//   How much goes this way?                    intensity    I
//   How much lands on each square meter?       irradiance   E
//   How bright does it look from here?         radiance     L
//
// - Flux is the light that a lamp sends out, or that a surface receives, each
//   second.
// - Intensity is the flux that a small lamp sends one way. It counts the flux
//   per unit of solid angle, which measures how wide a bundle of directions is,
//   in steradians (include/umbra/render/backend/density/density.h).
// - Irradiance is the flux that lands on a surface, per square meter.
// - Radiance is the flux that one narrow bundle of rays carries. It is counted
//   per steradian, and per square meter of the surface as seen from the
//   direction of the rays. A surface seen from the side looks narrower, by the
//   cosine of the angle to its normal (include/umbra/base/math/direction.h).
//
// An example. A small lamp has an intensity of 1 in every direction. All the
// directions together are 4π steradians, so its flux is 4π, about 12.6. On a
// surface that faces it from 1 m away, the irradiance is 1. From 2 m away it is
// ¼, because the same light spreads over four times the area.
//
// Radiance is what a path tracer follows. In empty space it is the same all
// along a ray, so it needs no correction for distance. Take a glowing panel
// seen from twice as far. A quarter of its light reaches the eye, but it also
// fills a quarter of the view. Each part of the panel looks as bright as
// before. The irradiance on a surface is the radiance from every direction
// above it, added up. Each direction is weighted by its cosine
// (include/umbra/render/backend/integrator/direct_light.h).
//
// Two sets of units. The same four quantities can be measured in two ways:
//
//                  as energy         as seen by the eye
//   flux           W                 lumen (lm)
//   intensity      W/sr              candela (cd), lm/sr
//   irradiance     W/m²              lux (lx), lm/m²
//   radiance       W/(m² sr)         nit, cd/m²
//
// - Radiometry measures light as energy, in watts (W).
// - Photometry measures it as a human eye sees it. The eye sees green well,
//   deep red poorly, and infrared not at all. So each wavelength is weighted by
//   how well the eye sees it, a curve called V(λ). It is 1 at 555 nm, a green,
//   and less everywhere else. One watt of light at 555 nm is 683 lumens, and
//   one watt of any other light is fewer. The number comes from the definition
//   of the candela, which fixes it at the frequency 540 × 10¹² Hz.
//
// The measures as seen by the eye have names of their own: luminous flux,
// luminous intensity, illuminance and luminance. A scene gives its lights in
// nits.
//
// How bright a light is. UsdLux is the part of USD that describes lights. It
// gives the luminance of a light by several numbers, which multiply:
//
// - intensity is the luminance in nits of a white light. A light of intensity 1
//   that the camera sees head-on gives a pixel the value 1.
// - exposure is a number of stops, a photographer's measure. Each stop doubles
//   the light. So 0 changes nothing, 2 gives four times the light, and −1 gives
//   half.
// - color is a color that multiplies the light, in a color space that the scene
//   names. The sync converts it into ACEScg
//   (include/umbra/base/bridge/ocio/ocio.h).
// - the color temperature, when it is enabled, tints the light (see below).
// - normalize, when it is on, divides by the size of the light.
//
// The size of a light. Without normalize, a panel of 4 m² sends twice the light
// of a panel of 2 m² that looks as bright. So making a lamp larger also lights
// the room more. With normalize, the luminance is divided by the area in square
// meters, as the transform has stretched it. The light it sends out then stays
// the same. For an intensity of 10:
//
//   area    luminance             flux of a flat panel, π · area · luminance
//   2 m²    10 / 2 = 5   nits     31.4 lm
//   4 m²    10 / 4 = 2.5 nits     31.4 lm
//
// This holds for spheres, rects, disks, cylinders and glowing meshes. A dome
// light, which stands for the sky, ignores normalize.
//
// A distant light stands for the sun. It has no area, only an angle: how wide
// it looks, in degrees, from edge to edge. With θ half that angle, clamped to 0
// to 180°, normalize divides by
//
//   1                   for θ = 0
//   π sin² θ            for 0 < θ ≤ 90°
//   (2 − sin² θ) π      for θ > 90°
//
// Up to θ = 90°, the intensity of a normalized distant light is then the
// illuminance, in lux, on a surface that faces it, whatever the angle is.
// Beyond, part of the light comes from behind that surface, and the surface
// receives less than that (include/umbra/render/backend/light/emitter.h).
//
// The luminance in nits is all of this in one formula, where s is the number
// that normalize divides by, or 1:
//
//   L = intensity · 2^exposure · color / s
//
// Shaping. Three more things change the light by its direction or by how the
// lamp is mounted:
//
// - The cone cuts the light off beyond an angle from the light's −Z axis, as
//   the shade of a lamp does.
// - An IES profile is a measured table of how a real lamp shines in each
//   direction (src/render/frontend/delegate/ies_profile.h).
// - The tilt factor is for a lamp whose light depends on how far it is tilted
//   (include/umbra/render/frontend/ies/ies_tilt.h). Each instance of the light
//   has its own.
//
// The blackbody. Heat a piece of iron, and it glows: first red, then orange,
// then nearly white. A blackbody is an ideal body that sends out light only
// because it is hot, and reflects none. The spectrum of that light, how much
// there is at each wavelength, depends on the temperature alone. So one number
// names a whole spectrum. That number is the color temperature, in kelvins (K).
// A kelvin is as large as a degree Celsius, and 0 K is the lowest temperature
// there is. A candle is near 1900 K and looks orange. 6500 K looks white.
// Higher temperatures look blue.
//
// Planck's law gives the spectrum. For the wavelength λ and the temperature T,
// it gives the radiance per meter of wavelength, in W/(m² sr m):
//
//   B(λ, T) = (2 h c² / λ⁵) · 1 / (exp(h c / (λ k_B T)) − 1)
//
// - h = 6.62607015 × 10⁻³⁴ J s is the Planck constant;
// - c = 299792458 m/s is the speed of light;
// - k_B = 1.380649 × 10⁻²³ J/K is the Boltzmann constant.
//
// umbra departs from UsdLux here. UsdLux turns the temperature into an RGB
// color, white at 6500 K, and multiplies the light's color by it. It also
// limits the temperature to 1000 to 10000 K. umbra keeps the temperature
// itself, any above 0 K, because it renders with spectra
// (docs/adr/0007-spectral-rendering-from-acescg.md).
// include/umbra/render/backend/spectrum/blackbody.h turns it into a tint.
//
// What the sync does. It reads the shape in meters, the color in ACEScg, the
// texture's file with its color space, the IES profile as a table, and where
// each instance of the light is over the shutter. It keeps the intensity, the
// exposure, normalize and the color temperature as the scene gives them, each
// with its unit (include/umbra/base/quantity/quantity.h). It cannot divide by
// the size yet, since each instance may be stretched differently. Host code
// computes the light of each instance as each device commits
// (include/umbra/render/backend/light/emitter.h).
//
// UsdLux also has controls that no real lamp has, such as one for the light
// that shines on the matte part of a surface alone. umbra does not follow them.
// It notes each one for a warning (docs/adr/0010-lights-are-physical.md).
//
// Sources:
// - Pixar, the UsdLux schema, third_party/OpenUSD/pxr/usd/usdLux/schema.usda;
//   the meaning of inputs:intensity, inputs:exposure, inputs:normalize,
//   inputs:color and inputs:colorTemperature of LightAPI.
// - BIPM, "The International System of Units (SI)", SI Brochure, 9th edition,
//   2019, https://www.bipm.org/en/publications/si-brochure; the 683 lm/W and
//   the constants of Planck's law, in section 2.2.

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

// The types of light that the delegate syncs. They are UsdLux's six shapes, the
// generic light type and the plugin light type. Of the last two, umbra takes
// only the PortalLights, and counts the others.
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

// Whether a light links geometry. To link is to say which prims a light shines
// on (lightLink), or which prims cast its shadows (shadowLink). By default each
// of the two is every prim. Hydra gives a light a category for any other
// choice, and the light then links geometry. umbra does not build linking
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

// Reads the emission of the mesh at `prim_id`, a mesh that glows
// (MeshLightAPI). The emission is the intensity, exposure, normalize, color and
// color temperature that the file description explains. The color converts into
// ACEScg. `notes` gains what the mesh light authors that umbra does not take
// (docs/adr/0010-lights-are-physical.md). Returns none when the mesh is not a
// mesh light.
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
  // Whether the light emits, or is a PortalLight, an opening that domes shine
  // through.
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
