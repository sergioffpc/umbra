// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A file that is compiled, and never run. It makes nvcc read the single-source
// code that no GPU program calls. It lives in the integrator, the module that
// depends on all the other rendering modules.
//
// The problem. Single-source code is written once, and compiled by clang for
// the CPU devices and by nvcc for the GPU devices
// (include/umbra/base/core/single_source.h). nvcc accepts less of C++ than
// clang does. It compiles a function for the GPU only when GPU code calls it.
// The GPU's path tracer (src/device/gpu/backend/wavefront.cu) calls most of the
// single-source functions. For any other, a change that nvcc refuses would go
// unseen.
//
// The solution. The kernels of this file call those other functions, so the
// build fails as soon as nvcc refuses one. A kernel is a function that a GPU
// runs in many threads at once. The kernels call:
//
// - density: the densities, carried between spaces, and the MIS weight;
// - guiding: the choice of a region of a guiding field, its density and a
//   direction drawn from it;
// - spectrum: the uplift of a color as a reflectance and as an illuminant, the
//   white and the observer;
// - quantity: the quantities, indices, counts, fractions and shutter times.
//
// The arithmetic of the kernels means nothing. Each result feeds the output
// only so that no call is left unused.

#include <array>
#include <cstdint>
#include <optional>
#include <tuple>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/hero_ratios.h"
#include "umbra/render/backend/density/mis_weight.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/uplift.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::integrator {

// What the indices and counts of CallQuantities number: the threads of a
// launch. No rendering module holds such a tag, so this check has its own.
struct LaunchThread {
  using Rep = std::uint32_t;
};

// Calls the operations of base/quantity's quantities, indices, counts,
// fractions and shutter times once per thread, writing a number they give
// at `out`.
__global__ void CallQuantities(float* out) {
  const base::quantity::Index<LaunchThread> thread(threadIdx.x);
  base::quantity::Index<LaunchThread> next = thread;
  ++next;
  const base::quantity::Count<LaunchThread> step = next - thread;
  const base::quantity::Meters<float> length(0.5F);
  const float ratio = (-length * 2.0F + length) / length;
  const bool shorter = length / 2.0F < length && (length <=> length) == 0;
  const base::quantity::Bytes size =
      base::quantity::kKiB * 2U + base::quantity::kKiB - base::quantity::kKiB;
  const base::quantity::Fraction share(0.5F);
  const bool ordered =
      thread < next && step == base::quantity::Count<LaunchThread>(1U) &&
      size > base::quantity::kKiB && share <= base::quantity::Fraction(1.0F);
  const base::quantity::FrameOffset open(-0.25);
  const base::quantity::FrameOffset close(0.25);
  const base::quantity::ShutterFraction frame(static_cast<float>(
      (base::quantity::FrameOffset() - open) / (close - open)));
  const bool blurred =
      open < close && frame > base::quantity::ShutterFraction();
  const base::quantity::Radians<float> angle = base::quantity::ToRadians(
      base::quantity::ToDegrees(base::math::Acos(ratio * share.Value())));
  // The units of light: a luminance exposed by stops, an intensity, and a
  // temperature beside the wavelength of base/quantity.
  const base::quantity::Nits<float> luminance =
      base::quantity::Nits<float>(2.0F) *
      base::quantity::ToLinearScale(base::quantity::Stops<float>(ratio));
  const bool lit = base::quantity::Candelas<float>(1.0F) >
                       base::quantity::Candelas<float>() &&
                   base::quantity::Kelvins<float>(6500.0F) >
                       base::quantity::Kelvins<float>() &&
                   base::quantity::Nanometers<float>(555.0F) >
                       base::quantity::Nanometers<float>();
  out[thread.Position()] =
      ordered && shorter && lit && blurred
          ? share.Value() * static_cast<float>(size / base::quantity::kKiB) +
                ratio + base::math::Sin(angle) + base::math::Cos(angle) +
                luminance / base::quantity::Nits<float>(1.0F) + frame.Value()
          : 0.0F;
}

// Calls the operations of the densities once per thread, and writes a number
// they give at `out`:
// 1. It takes the density of a point of a light, per square meter of the
//    light's own space, and carries it to the world.
// 2. It turns that density into one per steradian, seen from the point
//    `shaded`.
// 3. It weighs the result against a second way of drawing, or takes a delta.
__global__ void CallDensities(
    const base::math::Transformf<base::math::Light, base::math::World>*
        light_to_world,
    const base::math::Pointf<base::math::Light>* on_light,
    const base::math::Pointf<base::math::World>* shaded, float* out) {
  using Directional = density::SolidAngleDensity<base::math::World>;
  const auto normal =
      base::math::Normalf<base::math::Light>::Along({0.0F, 0.0F, -1.0F});
  const density::AreaDensity<base::math::World> per_area =
      density::ToSpace(density::Probability(0.5F) *
                           density::AreaDensity<base::math::Light>(2.0F),
                       normal, *light_to_world);
  const Directional from_area =
      density::ToSolidAngle(per_area, *shaded, (*light_to_world)(*on_light),
                            (*light_to_world)(normal));
  const Directional from_angle = density::ToSpace(
      density::SolidAngleDensity<base::math::Light>(0.5F),
      base::math::Directionf<base::math::Light>::FromUnit({0.0F, 0.0F, 1.0F}),
      *light_to_world);
  const density::SpectralDensity<Directional> other(from_angle);
  const density::SampledDensity<Directional> sampled =
      from_area < from_angle
          ? density::SampledDensity<Directional>(density::Delta{})
          : density::SampledDensity<Directional>(
                density::SpectralDensity<Directional>(
                    std::array<Directional, density::kPathWavelengths>{
                        from_area, from_area + from_angle, from_angle,
                        Directional()}));
  const density::WavelengthDensity per_nanometer(0.0025F);
  out[threadIdx.x] = sampled.Visit(
      [&](const density::SpectralDensity<Directional>& drawn) {
        const density::SpectralWeight weight = density::MisWeight(
            drawn, other, density::HeroRatios().After(other));
        return std::get<0>(weight.Lanes()) * (1.0F / drawn.Mean());
      },
      [&](density::Delta) { return 1.0F / per_nanometer; });
}

// Reads `field`, a guiding field in the GPU's memory, once per thread: it
// chooses the region at `point`, draws a direction from it, and writes the
// density of the drawn direction and of the direction +z at `out`, or 0 where
// the field has no answer.
__global__ void CallGuidingField(
    const guiding::GuidingField* field,
    const base::math::Pointf<base::math::World>* point, float* out) {
  const base::quantity::UniformNumber uniform(
      (static_cast<float>(threadIdx.x) + 0.5F) /
      static_cast<float>(blockDim.x));
  const std::optional<guiding::ChosenRegion> region =
      field->Choose(*point, uniform);
  if (!region.has_value()) {
    out[threadIdx.x] = 0.0F;
    return;
  }
  const guiding::FieldSample drawn = region->Sample(
      base::math::Point2f<base::math::UnitSquare>(uniform.Value(), 0.5F));
  out[threadIdx.x] =
      drawn.density.Value() +
      region
          ->Density(base::math::Directionf<base::math::World>::FromUnit(
              {0.0F, 0.0F, 1.0F}))
          .Value();
}

// Calls the uplift, the white and the observer once per thread. The kernel
// turns a color into a spectrum twice: as the reflectance of a surface, lit by
// the white, and as the light of a lamp. It writes the luminance of the sum of
// the two at `out`.
__global__ void CallSpectrum(const spectrum::SpectralTables* tables,
                             const base::colorimetry::Color* color,
                             float* out) {
  const spectrum::PathWavelengths wavelengths =
      spectrum::SampleWavelengths(base::quantity::UniformNumber(0.5F));
  const spectrum::SampledSpectrum reflected =
      spectrum::Uplift(*color, spectrum::SpectralKind::kReflectance,
                       wavelengths, *tables) *
      spectrum::WhiteAt(wavelengths, *tables);
  const spectrum::SampledSpectrum emitted =
      0.5F * spectrum::Uplift(*color, spectrum::SpectralKind::kIlluminant,
                              wavelengths, *tables);
  out[threadIdx.x] = std::get<1>(
      spectrum::ToXyz(reflected + emitted, wavelengths, *tables).xyz);
}

}  // namespace umbra::render::backend::integrator
