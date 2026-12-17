// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Kernels that call the single-source code of the rendering modules, so that
// nvcc compiles it. Nothing runs them. They live in the integrator, the
// module that depends on all the others.
//
// Single-source code is written once. Clang compiles it for the CPU devices,
// and nvcc for the GPU devices (see include/umbra/core/single_source.h).
// Without this file, nvcc would never see a function that only the CPU
// calls. Such a function could drift out of what nvcc accepts, unseen. With
// this file, the build fails as soon as one does.
//
// The kernels call, module by module:
//
// - sampling: the sampler, the densities and the MIS weight;
// - spectrum: the wavelengths, the observer and the uplift;
// - camera: camera rays;
// - film: the pixel filter and the film's accumulation;
// - light: the light shapes, the emitters and how they are sampled;
// - material: the fallback BSDF;
// - integrator: direct and indirect light, the weights of a path, and the
//   placeholder integrator;
// - device: the film's layout;
// - math: the directions that no other entry point calls;
// - core: the quantities, indices, counts and fractions.
//
// The kernels' arithmetic means nothing. Each result feeds the output only
// so that no call is left unused.

#include <array>
#include <cstdint>
#include <optional>

#include "umbra/camera/camera_rays.h"
#include "umbra/core/fraction.h"
#include "umbra/core/index.h"
#include "umbra/core/quantity.h"
#include "umbra/device/color.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/image.h"
#include "umbra/film/accumulation.h"
#include "umbra/film/pixel_filter.h"
#include "umbra/integrator/camera_samples.h"
#include "umbra/integrator/direct_light.h"
#include "umbra/integrator/indirect_light.h"
#include "umbra/integrator/path_throughput.h"
#include "umbra/integrator/placeholder.h"
#include "umbra/light/emitter.h"
#include "umbra/light/light_sampling.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/direction.h"
#include "umbra/math/ray.h"
#include "umbra/math/reach.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/trigonometry.h"
#include "umbra/math/values.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/hero_ratios.h"
#include "umbra/sampling/mis_weight.h"
#include "umbra/sampling/sampled_density.h"
#include "umbra/sampling/sampler.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/observer.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/uplift.h"
#include "umbra/spectrum/wavelengths.h"

namespace umbra::integrator {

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
                                 const device::FilmLayout* layout, float* out) {
  const auto column = static_cast<std::int32_t>(threadIdx.x);
  const sampling::Sampler sampler(column, 0, sampling::SamplerNumber(0U),
                                  sampling::SamplerNumber(0U), cache);
  const camera::CameraRay ray =
      camera::GenerateRay(*model, column, 0, DrawCameraSamples(sampler));
  // The camera ray in the space of a light placed at the identity.
  const math::Transformf<math::World, math::Light> world_to_light;
  const math::Transformf<math::Light, math::World> light_to_world;
  const light::ShapeRay local{
      .origin = world_to_light(ray.origin),
      .direction = world_to_light(ray.direction),
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  const light::ShapeHit hit = light::Intersect(*shape, local);
  const auto down =
      math::Directionf<math::World>::FromUnit({0.0F, 0.0F, -1.0F});
  out[threadIdx.x] = hit.parameter.Value() +
                     film::SamplePixelFilter({ray.time, ray.time}).x() +
                     math::Cosine(ray.direction, -down);
  const PixelSampling sampling{
      .camera = model,
      .sampler_cache = cache,
      .spectral_tables = tables,
      .frame = 0,
      .passes = {.first = 0, .end = 1},
  };
  const auto trace = [&](const camera::CameraRay&) {
    return FirstHit{
        .distance = math::DistanceAlong(ray.direction, hit.parameter),
        .normal = light_to_world(hit.normal),
    };
  };
  const device::PixelWindow window{
      .x_min = 0, .y_min = 0, .x_end = 32, .y_end = 1};
  const PixelSums sums = PlaceholderPixel(sampling, column, 0, trace);
  film::AccumulatePixel(
      film::Exposed(sums.Mean(), model->exposure_scale),
      {.before = 1, .batch = sums.samples()},
      device::PixelIndex(window, column, 0), *layout,
      {out, device::PixelIndex(window, window.x_end - 1, 0) + 1});
}

// What the indices and counts of CallQuantities number: the threads of a
// launch. No rendering module holds such a tag, so this check has its own.
struct LaunchThread {
  using Rep = std::uint32_t;
};

// Calls the operations of core's quantities, indices, counts and
// fractions once per thread, writing a number they give at `out`.
__global__ void CallQuantities(float* out) {
  const core::Index<LaunchThread> thread(threadIdx.x);
  core::Index<LaunchThread> next = thread;
  ++next;
  const core::Count<LaunchThread> step = next - thread;
  const core::Meters<float> length(0.5F);
  const float ratio = (-length * 2.0F + length) / length;
  const bool shorter = length / 2.0F < length && (length <=> length) == 0;
  const core::Bytes size = core::kKiB * 2U + core::kKiB - core::kKiB;
  const core::Fraction share(0.5F);
  const bool ordered = thread < next && step == core::Count<LaunchThread>(1U) &&
                       size > core::kKiB && share <= core::Fraction(1.0F);
  const core::Radians<float> angle =
      core::ToRadians(core::ToDegrees(math::Acos(ratio * share.Value())));
  out[thread.Position()] =
      ordered && shorter
          ? share.Value() * static_cast<float>(size / core::kKiB) + ratio +
                math::Sin(angle) + math::Cos(angle)
          : 0.0F;
}

// Calls the operations of sampling's densities once per thread, and writes
// a number they give at `out`. The kernel draws a point of a light per unit
// area of the light's space. It carries the density to the world. It sees
// the point from another point, per unit solid angle. It weighs that density
// against a second strategy, or takes a delta.
__global__ void CallDensities(
    const math::Transformf<math::Light, math::World>* light_to_world,
    const math::Pointf<math::Light>* on_light,
    const math::Pointf<math::World>* shaded, float* out) {
  using Directional = sampling::SolidAngleDensity<math::World>;
  const auto normal = math::Normalf<math::Light>::Along({0.0F, 0.0F, -1.0F});
  const sampling::AreaDensity<math::World> per_area = sampling::ToSpace(
      sampling::Probability(0.5F) * sampling::AreaDensity<math::Light>(2.0F),
      normal, *light_to_world);
  const Directional from_area =
      sampling::ToSolidAngle(per_area, *shaded, (*light_to_world)(*on_light),
                             (*light_to_world)(normal));
  const Directional from_angle = sampling::ToSpace(
      sampling::SolidAngleDensity<math::Light>(0.5F),
      math::Directionf<math::Light>::FromUnit({0.0F, 0.0F, 1.0F}),
      *light_to_world);
  const sampling::SpectralDensity<Directional> other(from_angle);
  const sampling::SampledDensity<Directional> sampled =
      from_area < from_angle
          ? sampling::SampledDensity<Directional>(sampling::Delta{})
          : sampling::SampledDensity<Directional>(
                sampling::SpectralDensity<Directional>(
                    std::array<Directional, sampling::kPathWavelengths>{
                        from_area, from_area + from_angle, from_angle,
                        Directional()}));
  const sampling::WavelengthDensity per_nanometer(0.0025F);
  out[threadIdx.x] = sampled.Visit(
      [&](const sampling::SpectralDensity<Directional>& drawn) {
        const sampling::SpectralWeight weight = sampling::MisWeight(
            drawn, other, sampling::HeroRatios().After(other));
        return std::get<0>(weight.Lanes()) * (1.0F / drawn.Mean());
      },
      [&](sampling::Delta) { return 1.0F / per_nanometer; });
}

// Calls the weights of a path once per thread, and writes their light at
// `out`. The calls are:
//
// - a light drawn at a vertex;
// - the path carried through the vertex by a BSDF's direction;
// - Russian roulette;
// - a light that the direction meets.
__global__ void CallPathThroughput(const float* density, float* out) {
  const sampling::SpectralDensity<DirectionDensity> drawn(
      DirectionDensity(*density + static_cast<float>(threadIdx.x)));
  const spectrum::SampledSpectrum value(0.5F);
  const PathWeight path;
  const spectrum::SampledSpectrum sampled =
      LightSampled(path, value, drawn, drawn);
  const std::optional<Bounce> bounce = Scatter(
      path, {
                .incoming =
                    math::Directionf<math::World>::FromUnit({0.0F, 0.0F, 1.0F}),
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
                             const device::Color* color, float* out) {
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
__global__ void CallDirectLight(const light::EmitterTable* lights,
                                const math::Pointf<math::World>* shaded,
                                const void* cache,
                                const spectrum::SpectralTables* tables,
                                float* out) {
  const sampling::Sampler sampler(static_cast<std::int32_t>(threadIdx.x), 0,
                                  sampling::SamplerNumber(0U),
                                  sampling::SamplerNumber(0U), cache);
  const spectrum::PathWavelengths wavelengths = DrawWavelengths(sampler);
  const auto up = math::Directionf<math::World>::FromUnit({0.0F, 0.0F, 1.0F});
  const auto normal = math::Normalf<math::World>::Along(up.AsVector());
  const PathVertex vertex{
      .shaded =
          {
              .surface =
                  {
                      .point = *shaded,
                      .normal = normal,
                      .reach = math::Reach(*shaded),
                  },
              .outgoing = up,
              .base_color = {.rgb = {0.5F, 0.5F, 0.5F}},
              .time = 0.5F,
          },
      .wavelengths = wavelengths,
      .path = {},
  };
  const material::Lambert<math::World> bsdf = BsdfAt(vertex, *tables);
  const DirectLight direct = SampleDirectLight(
      vertex, bsdf, DrawLightUniforms(sampler), *lights, *tables);
  const spectrum::SampledSpectrum seen =
      light::EmissionOf(*lights,
                        {
                            .emitter = 0,
                            .time = 0.5F,
                            .departure = {.normal = normal, .toward = up},
                        },
                        wavelengths, *tables);
  const sampling::SolidAngleDensity<math::World> met =
      light::DensityOf(*lights, {.point = *shaded, .time = 0.5F}, 0,
                       *shaded + direct.shadow_ray.direction)
          .Mean();
  float sky = 0.0F;
  if (!lights->infinite.empty()) {
    const std::uint32_t infinite = lights->infinite.front();
    sky = std::get<0>(light::InfiniteEmissionOf(*lights, infinite,
                                                {.direction = up, .time = 0.5F},
                                                wavelengths, *tables)
                          .Lanes()) +
          light::DensityToward(*lights, infinite, 0.5F, up).Mean().Value();
  }
  const std::optional<Continuation> next =
      ContinuePath(vertex, bsdf, DrawBounceUniforms(NextVertex(sampler)), 0);
  const float onward =
      next.has_value() ? next->origin.z() + next->direction.z() : 0.0F;
  out[threadIdx.x] = math::Length(direct.shadow_ray.direction) +
                     std::get<0>((direct.light + seen).Lanes()) + met.Value() +
                     sky + onward;
}

}  // namespace umbra::integrator
