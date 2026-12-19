// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Kernels that call the single-source code of the rendering modules, so that
// nvcc compiles it. Nothing runs them. They live in the integrator, the
// module that depends on all the others.
//
// Single-source code is written once. Clang compiles it for the CPU devices,
// and nvcc for the GPU devices (see include/umbra/base/core/single_source.h).
// Without this file, nvcc would never see a function that only the CPU
// calls. Such a function could drift out of what nvcc accepts, unseen. With
// this file, the build fails as soon as one does.
//
// The kernels call, module by module:
//
// - sampler: the sampler;
// - density: the densities and the MIS weight;
// - spectrum: the wavelengths, the observer and the uplift;
// - camera: camera rays;
// - pixel: the pixel filter and the film's accumulation;
// - light: the light shapes, the emitters and how they are sampled;
// - material: the fallback BSDF;
// - integrator: direct and indirect light, the weights of a path, the steps
//   of a path between its traces, and the placeholder integrator;
// - film, of contract: the film's layout;
// - math: the directions that no other entry point calls;
// - quantity: the quantities, indices, counts and fractions.
//
// The kernels' arithmetic means nothing. Each result feeds the output only
// so that no call is left unused.

#include <array>
#include <cstdint>
#include <optional>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/image.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/hero_ratios.h"
#include "umbra/render/backend/density/mis_weight.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/integrator/camera_samples.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/indirect_light.h"
#include "umbra/render/backend/integrator/light_met.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/integrator/pixel_sums.h"
#include "umbra/render/backend/integrator/placeholder.h"
#include "umbra/render/backend/integrator/surface_met.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_sampling.h"
#include "umbra/render/backend/light/light_shapes.h"
#include "umbra/render/backend/pixel/accumulation.h"
#include "umbra/render/backend/pixel/pixel_filter.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/uplift.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::integrator {

// Calls every single-source entry point once per thread. The calls are:
//
// - a camera ray from the sampler's samples;
// - the ray's intersection with a light's shape;
// - the pixel filter's sampling;
// - the cosine of the ray's direction with a direction made by the checked
//   construction;
// - a placeholder pixel of one pass, accumulated into a film of 32 × 1
//   pixels at `out`, whose running means the kernel updates.
__global__ void CallSingleSource(const camera::CameraModel* model,
                                 const void* cache,
                                 const spectrum::SpectralTables* tables,
                                 const light::LightShape* shape,
                                 const contract::film::FilmLayout* layout,
                                 float* out) {
  const auto column = static_cast<std::int32_t>(threadIdx.x);
  const sampler::Sampler sampler(column, 0, sampler::SamplerNumber(0U),
                                 sampler::SamplerNumber(0U), cache);
  const camera::CameraRay ray =
      camera::GenerateRay(*model, column, 0, DrawCameraSamples(sampler));
  // The camera ray in the space of a light placed at the identity.
  const base::math::Transformf<base::math::World, base::math::Light>
      world_to_light;
  const base::math::Transformf<base::math::Light, base::math::World>
      light_to_world;
  const light::ShapeRay local{
      .origin = world_to_light(ray.origin),
      .direction = world_to_light(ray.direction),
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  const light::ShapeHit hit = light::Intersect(*shape, local);
  const auto down =
      base::math::Directionf<base::math::World>::FromUnit({0.0F, 0.0F, -1.0F});
  out[threadIdx.x] =
      hit.parameter.Value() +
      pixel::SamplePixelFilter({ray.time.Value(), ray.time.Value()}).x() +
      base::math::Cosine(ray.direction, -down);
  const PixelSampling sampling{
      .camera = model,
      .sampler_cache = cache,
      .spectral_tables = tables,
      .frame = base::quantity::FrameIndex(0),
      .passes = {.first = base::quantity::PassIndex(0),
                 .end = base::quantity::PassIndex(1)},
  };
  const auto trace = [&](const camera::CameraRay&) {
    return FirstHit{
        .distance = base::math::DistanceAlong(ray.direction, hit.parameter),
        .normal = light_to_world(hit.normal),
    };
  };
  const contract::product::PixelWindow window{
      .x_min = 0, .y_min = 0, .x_end = 32, .y_end = 1};
  const PixelSums sums = PlaceholderPixel(sampling, column, 0, trace);
  pixel::AccumulatePixel(
      pixel::Exposed(sums.Mean(), model->exposure_scale),
      {.before = base::quantity::SampleCount(1), .batch = sums.samples()},
      contract::film::PixelIndex(window, column, 0), *layout,
      {out, contract::film::PixelIndex(window, window.x_end - 1, 0) + 1});
}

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

// Calls the operations of sampling's densities once per thread, and writes
// a number they give at `out`. The kernel draws a point of a light per unit
// area of the light's space. It carries the density to the world. It sees
// the point from another point, per unit solid angle. It weighs that density
// against a second strategy, or takes a delta.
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

// Calls the weights of a path once per thread, and writes their light at
// `out`. The calls are:
//
// - a light drawn at a vertex;
// - the path carried through the vertex by a BSDF's direction;
// - Russian roulette;
// - a light that the direction meets.
__global__ void CallPathThroughput(const float* density, float* out) {
  const density::SpectralDensity<DirectionDensity> drawn(
      DirectionDensity(*density + static_cast<float>(threadIdx.x)));
  const spectrum::SampledSpectrum value(0.5F);
  const PathWeight path;
  const spectrum::SampledSpectrum sampled =
      LightSampled(path, value, drawn, drawn);
  const std::optional<Bounce> bounce = Scatter(
      path, {
                .incoming = base::math::Directionf<base::math::World>::FromUnit(
                    {0.0F, 0.0F, 1.0F}),
                .value = value,
                .cosine = 0.5F,
                .density = drawn,
            });
  const std::optional<PathWeight> survivor =
      bounce.has_value() ? Roulette(bounce->path, kBouncesBeforeRoulette, 0.5F)
                         : std::nullopt;
  const spectrum::SampledSpectrum met =
      survivor.has_value()
          ? LightMet(*survivor, bounce->scattering, value, drawn)
          : spectrum::SampledSpectrum();
  out[threadIdx.x] = std::get<0>((sampled + met).Lanes());
}

// Calls the uplift, the white and the observer once per thread. The kernel
// uplifts a color as a reflectance and as an illuminant. It writes the
// luminance of their sum at `out`.
__global__ void CallSpectrum(const spectrum::SpectralTables* tables,
                             const base::colorimetry::Color* color,
                             float* out) {
  const spectrum::PathWavelengths wavelengths =
      spectrum::SampleWavelengths(0.5F);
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

// Calls the steps of direct and indirect light once per thread. The kernel
// draws a light from the emitters of `lights` for the point `shaded`, with
// the sampler of `cache`. It writes the light at `out`, plus four more
// numbers:
//
// - the length of the shadow ray;
// - what a camera sees of the first emitter;
// - the density of a point on that emitter;
// - what a ray that leaves the scene upward sees of the first infinite
//   emitter, and its density;
// - the ray along which the path goes on.
__global__ void CallDirectLight(
    const light::EmitterTable* lights,
    const base::math::Pointf<base::math::World>* shaded, const void* cache,
    const spectrum::SpectralTables* tables, float* out) {
  const sampler::Sampler sampler(static_cast<std::int32_t>(threadIdx.x), 0,
                                 sampler::SamplerNumber(0U),
                                 sampler::SamplerNumber(0U), cache);
  const spectrum::PathWavelengths wavelengths = DrawWavelengths(sampler);
  const auto up =
      base::math::Directionf<base::math::World>::FromUnit({0.0F, 0.0F, 1.0F});
  const auto normal =
      base::math::Normalf<base::math::World>::Along(up.AsVector());
  // The path's time, halfway through the shutter.
  const base::quantity::ShutterFraction mid_shutter(0.5F);
  const PathVertex vertex{
      .shaded =
          {
              .surface =
                  {
                      .point = *shaded,
                      .normal = normal,
                      .reach = base::math::Reach(*shaded),
                  },
              .outgoing = up,
              .base_color = {.rgb = {0.5F, 0.5F, 0.5F}},
              .time = mid_shutter,
          },
      .wavelengths = wavelengths,
      .path = {},
  };
  const material::Lambert<base::math::World> bsdf = BsdfAt(vertex, *tables);
  const DirectLight direct = SampleDirectLight(
      vertex, bsdf, DrawLightUniforms(sampler), *lights, *tables);
  const spectrum::SampledSpectrum seen =
      light::EmissionOf(*lights,
                        {
                            .emitter = 0,
                            .time = mid_shutter,
                            .departure = {.normal = normal, .toward = up},
                        },
                        wavelengths, *tables);
  const density::SolidAngleDensity<base::math::World> met =
      light::DensityOf(*lights, {.point = *shaded, .time = mid_shutter}, 0,
                       *shaded + direct.shadow_ray.direction)
          .Mean();
  float sky = 0.0F;
  if (!lights->infinite.empty()) {
    const std::uint32_t infinite = lights->infinite.front();
    sky =
        std::get<0>(
            light::InfiniteEmissionOf(*lights, infinite,
                                      {.direction = up, .time = mid_shutter},
                                      wavelengths, *tables)
                .Lanes()) +
        light::DensityToward(*lights, infinite, mid_shutter, up).Mean().Value();
  }
  const std::optional<Continuation> next =
      ContinuePath(vertex, bsdf, DrawBounceUniforms(NextVertex(sampler)), 0);
  const float onward =
      next.has_value() ? next->origin.z() + next->direction.z() : 0.0F;
  out[threadIdx.x] = base::math::Length(direct.shadow_ray.direction) +
                     std::get<0>((direct.light + seen).Lanes()) + met.Value() +
                     sky + onward;
}

// Calls the steps of a path that a device takes between its traces, once per
// thread, and writes a number they give at `out`. A ray from the camera meets
// a surface, which the kernel shades. Its ray then meets the shape of the
// first emitter, from the front. A ray that leaves the scene upward sees the
// infinite emitters. The path's sample sums the light of all three.
__global__ void CallPathSteps(const light::EmitterTable* lights,
                              const void* cache,
                              const spectrum::SpectralTables* tables,
                              float* out) {
  const sampler::Sampler sampler(static_cast<std::int32_t>(threadIdx.x), 0,
                                 sampler::SamplerNumber(0U),
                                 sampler::SamplerNumber(0U), cache);
  const auto up =
      base::math::Directionf<base::math::World>::FromUnit({0.0F, 0.0F, 1.0F});
  const auto down = -up;
  const base::math::Transformf<base::math::Object, base::math::World> placed;
  const SurfaceMet surface{
      .origin = base::math::Pointf<base::math::World>(0.0F, 0.0F, 2.0F),
      .direction = down,
      .time = base::quantity::ShutterFraction(0.5F),
      .parameter = base::math::RayParameter<float>(2.0F),
      .normal = base::math::Normalf<base::math::World>::Along(up.AsVector()),
      .placement =
          base::math::ReachOf(base::math::Boxf<base::math::Object>(
                                  {-1.0F, -1.0F, -1.0F}, {1.0F, 1.0F, 1.0F}),
                              placed),
      .base_color = {.rgb = {0.5F, 0.5F, 0.5F}},
  };
  const ArrivingPath arriving{
      .wavelengths = DrawWavelengths(sampler),
      .bounces = 1,
  };
  const VertexShading shading = ShadeVertex(
      {
          .shaded = ShadedPointAt(surface),
          .wavelengths = arriving.wavelengths,
          .path = {},
      },
      sampler, *lights, *tables, 0);
  const light::EmitterFacing facing = light::FacingOf(
      light::Placement(),
      base::math::Normalf<base::math::Light>::Along({0.0F, 0.0F, -1.0F}),
      up.AsVector());
  spectrum::SampledSpectrum light = shading.direct.light;
  if (!lights->emitters.empty()) {
    light = light + EmitterLight(*lights, arriving,
                                 {
                                     .emitter = 0,
                                     .side = facing.side,
                                     .normal = facing.normal,
                                     .origin = surface.origin,
                                     .direction = up,
                                     .time = surface.time,
                                     .parameter = surface.parameter,
                                 },
                                 *tables);
  }
  light =
      light + EscapedLight(*lights, arriving,
                           {.direction = up, .time = surface.time}, *tables);
  PixelSums sums;
  sums.Add(PathSampleOf(light, arriving.wavelengths, FirstSurfaceAt(surface),
                        *tables));
  out[threadIdx.x] =
      std::get<1>(sums.Mean().color.xyz) +
      (shading.next.has_value() ? shading.next->direction.z() : 0.0F);
}

}  // namespace umbra::render::backend::integrator
