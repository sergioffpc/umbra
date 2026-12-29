// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A bounce that draws its direction from the material or from a guiding field,
// one or the other at random. This file owns the mix of the two, and the share
// of bounces that the field draws.
//
// Path guiding is the whole of it: a frame first learns, from paths that it
// traces, from which directions light reaches each part of the scene
// (include/umbra/contract/pass/learning.h). Its bounces then go those ways
// more often, as this file says.
//
// The problem. A bounce draws the direction in which a path goes on from the
// BSDF of the surface (include/umbra/render/backend/material/bsdf_sample.h).
// The BSDF knows where the surface sends light, and nothing of where light
// comes from. In a room lit through a small window, few of its directions find
// the window, and the image is grainy. A guiding field knows from which
// directions light reaches each part of the scene
// (include/umbra/render/backend/guiding/guiding_field.h). But it knows nothing
// of the surface: it may send a bounce into the surface, or toward light that
// the surface hardly sends on. And a field that learned badly points the wrong
// way.
//
// The solution. Each bounce draws from one of the two, chosen at random: from
// the field with the probability s, kGuidedShare, and from the BSDF otherwise.
// Whichever drew the direction, its density is that of the mix: the density
// with which this whole way of drawing gives that direction,
//
//   p(ω) = (1 − s) p_BSDF(ω) + s p_field(ω)
//
// (include/umbra/render/backend/density/density.h explains a mixture). The
// path divides what the bounce carries by p, as it would by the BSDF's density
// alone (include/umbra/render/backend/integrator/path_throughput.h). The image
// therefore converges to the same light, whatever the field says. A wrong
// field costs noise, never a wrong image: wherever the surface sends light,
// the BSDF's half alone keeps p at least (1 − s) p_BSDF.
//
// Every density the bounce needs is that of the mix. Next event estimation
// weighs the light it draws against the bounce's own ray
// (include/umbra/render/backend/density/mis_weight.h). It needs the density
// with which the bounce would have drawn the light's direction, and that is p.
// When the bounce's ray meets a light, the path keeps the p of its direction
// for the same weighing (Scattering, in path_throughput.h). So the two ways of
// finding a light share it as before, with p in place of the BSDF's density.
//
// One region per bounce. A field reads one of the regions near a point,
// chosen at random (guiding_field.h). A bounce chooses its region once, before
// next event estimation, and keeps it for the direction it draws and for every
// density it evaluates. A density from another region would not be the
// density with which the bounce drew.
//
// Times the cosine. What a matte surface sends on from a direction is the
// light arriving from there times the cosine of its angle with the normal: a
// grazing direction adds little, and one from inside the surface nothing. The
// field knows only the light arriving. So the region that a bounce chooses
// multiplies its density by the cosine with the normal on the side the path
// comes from, before the bounce draws from it (ChosenRegion::TimesCosine, in
// include/umbra/render/backend/guiding/chosen_region.h). Fewer of its draws
// then go into the surface or along it, and a guided pass has less noise
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md says how
// much).
//
// Under the surface. The field has a density over the whole sphere of
// directions, and some of it may lie inside the surface. A direction drawn
// there is never followed: the bounce draws nothing, and the path ends. Its
// light was 0 anyway, since the surface sends nothing on from inside. The mix
// keeps the field's full density, without scaling up the part above the
// surface. So the draws lost under the surface count as draws that found no
// light, and the estimate stays right:
//
//            normal
//              ▲      field's lobe
//          ╲   │   ╱  ╲
//           ╲  │  ╱    ╲   the part above is followed
//   ─────────╲─●─╱──────╲───  surface
//             ╲ ╱        ╲  the part below ends the path
//
// Russian roulette. A direction that the field draws often has a large
// density in the mix, so the path's β after the bounce is small: f cos θ over
// a large p. Roulette, which ends paths of small β, would then end most of the
// paths that the field sends toward the light
// (include/umbra/render/backend/integrator/path_throughput.h). So roulette
// judges a guided bounce by the β that the material alone would give its
// direction, f cos θ over p_BSDF (DrawnOverOwn). That leaves a guided pass
// with much less noise
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md says how
// much).
//
// When the field is not used. The bounce draws from the BSDF alone, with the
// BSDF's own density, in three cases:
// - the device holds no field, and the integrator never asks for one;
// - the field has nothing to say at the point: the point lies outside its box,
//   or its region learned no light (GuidingField::Choose);
// - the BSDF has a delta lobe, such as a mirror's, which sends light from one
//   direction only. The field cannot draw that direction, and a mix of a delta
//   with a density has no density to divide by.
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and neither allocates nor waits
// (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md).
//
// Sources:
// - Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling
//   Techniques for Monte Carlo Rendering", SIGGRAPH 1995: one sample drawn
//   from a mixture of strategies, divided by the mixture's density.
// - Thomas Müller, Markus Gross and Jan Novák, "Practical Path Guiding for
//   Efficient Light-Transport Simulation", Computer Graphics Forum 36(4),
//   2017: guiding a bounce by a learned field and the BSDF, half of the
//   bounces each.
// - Sebastian Herholz, Oskar Elek, Jiří Vorba, Hendrik Lensch and Jaroslav
//   Křivánek, "Product Importance Sampling for Light Transport Path Guiding",
//   Computer Graphics Forum 35(4), 2016: the field times the cosine.

#pragma once

#include <array>
#include <cmath>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/guiding/chosen_region.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// s, the share of the bounces that a guiding field draws, where the field has
// something to say. One half keeps the BSDF's half of every bounce. A bounce
// then carries at most twice what it would carry with the BSDF alone, so a
// field that points the wrong way costs some noise, and no more. It is the
// share with which Müller, Gross and Novák start (see the file's description).
// In the sunlit room of examples/, a quarter and three quarters give more
// noise than one half.
inline constexpr density::Probability kGuidedShare(0.5F);

// The random numbers of a bounce that a guiding field may draw, each spread
// evenly over [0, 1), and so each a fraction of that interval.
struct GuidingUniforms {
  // The one that chooses the region of the field (GuidingField::Choose).
  base::quantity::Fraction region;
  // The one that chooses whether the field or the BSDF draws the direction.
  base::quantity::Fraction strategy;
};

// The random numbers with which the bounce from one vertex reads a guiding
// field. `sampler` is the sampler of the vertex. They draw from a domain of
// their own (include/umbra/render/backend/sampler/sampler.h). A device without
// a field never draws them, and the other numbers of the vertex do not depend
// on them.
UMBRA_HOST_DEVICE [[nodiscard]] inline GuidingUniforms DrawGuidingUniforms(
    const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 2> drawn{};
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kGuiding))
      .drawSample<2>(drawn.data());
  return {
      .region = base::quantity::Fraction(drawn.front()),
      .strategy = base::quantity::Fraction(drawn.back()),
  };
}

// The BSDF `Bsdf` of one bounce, mixed with the region of a guiding field that
// the bounce chose (see the file's description). It has the members of a BSDF,
// and a path uses it wherever it would use the BSDF.
//
// `Bsdf` is a material's BSDF, such as Lambert's. Its HasDeltaLobe says
// whether it has a delta lobe. `Region` is how the device reads the region
// that the bounce chose: a CPU device's ChosenRegion keeps its lobes, and a GPU
// device's StreamedRegion reads them again at each density
// (include/umbra/render/backend/guiding/streamed_region.h).
template <typename Bsdf, typename Region = guiding::ChosenRegion>
class GuidedBsdf {
 public:
  // `bsdf` mixed with `region`, the region that the bounce chose, or none
  // where the field has nothing to say. `strategy`, in [0, 1), chooses the
  // field when it lies below kGuidedShare. A BSDF with a delta lobe ignores
  // the region.
  UMBRA_HOST_DEVICE GuidedBsdf(const Bsdf& bsdf,
                               const std::optional<Region>& region,
                               base::quantity::Fraction strategy)
      UMBRA_NONBLOCKING : bsdf_(bsdf),
                          region_(bsdf.HasDeltaLobe() ? std::nullopt : region),
                          strategy_(strategy) {}

  // `bsdf` mixed with the region of `field` that the bounce at `point`, seen
  // from `outgoing`, chooses with `uniforms`, times the cosine (see Guide).
  // The region is made in place: it is too large to copy on a GPU (see
  // GuidingField::ChooseInto). A BSDF with a delta lobe chooses none.
  UMBRA_HOST_DEVICE GuidedBsdf(
      const Bsdf& bsdf, const guiding::GuidingField& field,
      const base::math::Pointf<base::math::World>& point,
      const base::math::Directionf<base::math::World>& outgoing,
      const GuidingUniforms& uniforms) UMBRA_NONBLOCKING
      : bsdf_(bsdf),
        strategy_(uniforms.strategy) {
    if (bsdf.HasDeltaLobe()) {
      return;
    }
    field.ChooseInto(region_, point, uniforms.region.Value());
    if (region_.has_value()) {
      const float side =
          std::copysign(1.0F, base::math::Cosine(bsdf.normal(), outgoing));
      region_->TimesCosine(base::math::Directionf<base::math::World>::FromUnit(
          side * bsdf.normal().AsVector()));
    }
  }

  // f(ωᵢ, ωₒ) per steradian, the BSDF's own.
  UMBRA_HOST_DEVICE [[nodiscard]] spectrum::SampledSpectrum operator()(
      const base::math::Directionf<base::math::World>& incoming,
      const base::math::Directionf<base::math::World>& outgoing) const
      UMBRA_NONBLOCKING {
    return bsdf_(incoming, outgoing);
  }

  // The normal that the BSDF is about.
  UMBRA_HOST_DEVICE [[nodiscard]] const base::math::Normalf<base::math::World>&
  normal() const UMBRA_NONBLOCKING UMBRA_LIFETIMEBOUND {
    return bsdf_.normal();
  }

  // Whether the BSDF has a delta lobe. The bounce then draws from the BSDF
  // alone.
  UMBRA_HOST_DEVICE [[nodiscard]] bool HasDeltaLobe() const UMBRA_NONBLOCKING {
    return bsdf_.HasDeltaLobe();
  }

  // The density with which Sample drew `sample` for `outgoing`, over the
  // density with which the BSDF alone draws it, for the hero: what Russian
  // roulette judges the bounce by (see the file's description). 1 without a
  // region, and for a delta.
  UMBRA_HOST_DEVICE [[nodiscard]] float DrawnOverOwn(
      const material::BsdfSample<base::math::World>& sample,
      const base::math::Directionf<base::math::World>& outgoing) const
      UMBRA_NONBLOCKING {
    if (!region_.has_value()) {
      return 1.0F;
    }
    return sample.density.Visit(
        [&](const DirectionDensities& drawn) {
          const float own =
              std::get<0>(bsdf_.Density(sample.incoming, outgoing).Lanes())
                  .Value();
          const float mixed = std::get<0>(drawn.Lanes()).Value();
          return own > 0.0F ? mixed / own : 1.0F;
        },
        [](density::Delta /*delta*/) { return 1.0F; });
  }

  // The density with which Sample draws `incoming` for `outgoing`, at each
  // wavelength: (1 − s) p_BSDF + s p_field, or the BSDF's own without a
  // region.
  UMBRA_HOST_DEVICE
  [[nodiscard]] density::SpectralDensity<
      density::SolidAngleDensity<base::math::World>>
  Density(const base::math::Directionf<base::math::World>& incoming,
          const base::math::Directionf<base::math::World>& outgoing) const
      UMBRA_NONBLOCKING {
    if (!region_.has_value()) {
      return bsdf_.Density(incoming, outgoing);
    }
    return Mix(bsdf_.Density(incoming, outgoing), region_->Density(incoming));
  }

  // Draws a direction for `outgoing` with `uniform`: from the field when the
  // strategy chose it, and from the BSDF otherwise. Returns none when the
  // BSDF draws none, and when the field draws a direction under the surface.
  UMBRA_HOST_DEVICE
  [[nodiscard]] std::optional<material::BsdfSample<base::math::World>> Sample(
      const base::math::Directionf<base::math::World>& outgoing,
      const base::math::Point2f<base::math::UnitSquare>& uniform) const
      UMBRA_NONBLOCKING {
    if (!region_.has_value()) {
      return bsdf_.Sample(outgoing, uniform);
    }
    if (strategy_.Value() < kGuidedShare.Value()) {
      return FromField(outgoing, region_->Sample(uniform));
    }
    std::optional<material::BsdfSample<base::math::World>> sample =
        bsdf_.Sample(outgoing, uniform);
    if (!sample.has_value()) {
      return std::nullopt;
    }
    const Region& region = *region_;
    const base::math::Directionf<base::math::World> incoming = sample->incoming;
    sample->density = sample->density.Visit(
        [&](const DirectionDensities& drawn) {
          return density::SampledDensity<
              density::SolidAngleDensity<base::math::World>>(
              Mix(drawn, region.Density(incoming)));
        },
        [](density::Delta delta) {
          return density::SampledDensity<
              density::SolidAngleDensity<base::math::World>>(delta);
        });
    return sample;
  }

 private:
  // The four densities of one direction, one per wavelength.
  using DirectionDensities =
      density::SpectralDensity<density::SolidAngleDensity<base::math::World>>;

  // The density of the mix, at each wavelength, from the BSDF's densities
  // `bsdf` and the field's density `field`. The field's is the same at every
  // wavelength.
  UMBRA_HOST_DEVICE [[nodiscard]] static DirectionDensities Mix(
      const DirectionDensities& bsdf,
      density::SolidAngleDensity<base::math::World> field) UMBRA_NONBLOCKING {
    const density::Probability rest(1.0F - kGuidedShare.Value());
    const density::SolidAngleDensity<base::math::World> guided =
        kGuidedShare * field;
    const auto& [first, second, third, fourth] = bsdf.Lanes();
    return DirectionDensities(
        std::array<density::SolidAngleDensity<base::math::World>,
                   density::kPathWavelengths>{
            (rest * first) + guided,
            (rest * second) + guided,
            (rest * third) + guided,
            (rest * fourth) + guided,
        });
  }

  // The bounce along `drawn`, a direction that the field drew for
  // `outgoing`, or none when it lies under the surface (see the file's
  // description).
  UMBRA_HOST_DEVICE
  [[nodiscard]] std::optional<material::BsdfSample<base::math::World>>
  FromField(const base::math::Directionf<base::math::World>& outgoing,
            const guiding::FieldSample& drawn) const UMBRA_NONBLOCKING {
    const float cosine = base::math::Cosine(normal(), drawn.direction);
    if (!(cosine * base::math::Cosine(normal(), outgoing) > 0.0F)) {
      return std::nullopt;
    }
    return material::BsdfSample<base::math::World>{
        .incoming = drawn.direction,
        .value = bsdf_(drawn.direction, outgoing),
        .cosine = std::fabs(cosine),
        .density = Mix(bsdf_.Density(drawn.direction, outgoing), drawn.density),
    };
  }

  // The material's BSDF.
  Bsdf bsdf_;
  // The region the bounce chose, or none when the bounce draws from the BSDF
  // alone.
  std::optional<Region> region_;
  // Chooses the field when below kGuidedShare.
  base::quantity::Fraction strategy_;
};

// The density with which `bsdf` drew `sample` for `outgoing`, over the
// density with which its material alone draws it: 1 for a material's BSDF,
// which draws alone.
template <typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline float DrawnOverOwn(
    const Bsdf& /*bsdf*/,
    const material::BsdfSample<base::math::World>& /*sample*/,
    const base::math::Directionf<base::math::World>& /*outgoing*/)
    UMBRA_NONBLOCKING {
  return 1.0F;
}

// The same for a guided bounce (GuidedBsdf::DrawnOverOwn).
template <typename Bsdf, typename Region>
UMBRA_HOST_DEVICE [[nodiscard]] inline float DrawnOverOwn(
    const GuidedBsdf<Bsdf, Region>& bsdf,
    const material::BsdfSample<base::math::World>& sample,
    const base::math::Directionf<base::math::World>& outgoing)
    UMBRA_NONBLOCKING {
  return bsdf.DrawnOverOwn(sample, outgoing);
}

// `bsdf` at `point`, guided by `field` with `uniforms`: the bounce chooses its
// region of `field` here, once (see the file's description), and reads it as
// a `Region`.
template <typename Region = guiding::ChosenRegion, typename Bsdf>
UMBRA_HOST_DEVICE [[nodiscard]] inline GuidedBsdf<Bsdf, Region> Guide(
    const Bsdf& bsdf, const guiding::GuidingField& field,
    const base::math::Pointf<base::math::World>& point,
    const base::math::Directionf<base::math::World>& outgoing,
    const GuidingUniforms& uniforms) UMBRA_NONBLOCKING {
  return GuidedBsdf<Bsdf, Region>(bsdf, field, point, outgoing, uniforms);
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
