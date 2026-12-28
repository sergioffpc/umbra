// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The learning phase of a frame: the small images that a render node traces
// before the frame renders, the samples of light it keeps of them, and how
// its devices learn what to do. This file owns the learning phase and the
// light sample.
//
// The problem. A bounce of a path picks its direction from the material
// alone, and rarely finds light that comes through a small window. A guiding
// field says from which directions light reaches each part of the scene, and
// sends more bounces that way
// (include/umbra/render/backend/integrator/guided_bsdf.h). Someone has to
// learn that field, before the first pass of the image, so that every pass is
// guided alike.
//
// The solution. Each guided frame starts with a learning phase
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md):
//
//   own render node                 coordinator node
//   traces round 1, unguided  ───▶  trains the field on its samples
//   traces round 2, guided    ───▶  trains the field again
//   ... kLearningRounds rounds
//   renders the image, guided ◀───  the field, to every render node
//
// - The render node that the coordinator node started on its own machine
//   traces. Its devices render a small image through each camera of the
//   frame: one pixel in kLearningStride across and down, so one in 16, and
//   kLearningPasses passes a round.
// - At each bounce, a path keeps a light sample: where the bounce was, the
//   direction it went in, the light that came back from there, the density
//   with which the bounce drew that direction, and how far the light came
//   from.
// - The coordinator node trains the field from the samples, with Open PGL
//   (include/umbra/base/bridge/openpgl/field.h). Each round after the first
//   is guided by the field of the rounds before it, so it finds more of the
//   light that is hard to find.
// - The field then goes to every render node, which renders the frame's
//   image guided by it.
//
// The learning phase leaves nothing in a film, a checkpoint or a file. Its
// passes are numbered from kLearningFirstPass, beyond any pass of an image,
// so their random numbers are none of the image's.
//
// A run with a display shows the small images, enlarged, until the frame's
// own pixels replace them (src/coordinator/run/film_display.h). So the whole
// frame is seen before its first image tiles arrive. The render node then
// sends each camera's small image after each round: the color of each of its
// pixels, the mean of the passes traced so far. A run without a display
// keeps no pixel of them.
//
// Who does what on a render node. The network side of the render node knows
// the messages, and the render side knows the devices. FrameGuidance is
// what they share: the network side implements it, and each device's thread
// asks it, between its commit and the frame's first product, what to do
// next (GuidanceStep).

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// Is the tag of the rounds of a learning phase.
struct LearningRound {
  using Rep = std::uint32_t;
};

// A round of a learning phase, from 0.
using RoundIndex = base::quantity::Index<LearningRound>;
// How many rounds.
using RoundCount = base::quantity::Count<LearningRound>;

// Is the tag of light samples, which a learning phase counts in millions.
struct Light {
  using Rep = std::uint64_t;
};

// How many light samples.
using LightSampleCount = base::quantity::Count<Light>;

// Is the tag of the steps that a render node's devices take in a learning
// phase.
struct Guidance {
  using Rep = std::uint32_t;
};

// How many steps the devices have taken.
using StepCount = base::quantity::Count<Guidance>;

// How much a learning phase traces: kLearningRounds rounds of
// kLearningPasses passes of a small image of 1 pixel in 16. These are fixed
// numbers, and not a share of the frame's passes. The phase holds every render
// node of the frame, so a share would cost more the more render nodes a frame
// has. And a field learns most of what it can from few samples. In the sunlit
// room of examples/ at 4K, these numbers trace 19 million samples in 4 s, half
// of it training, and the field lowers the noise of a pass by 70%. 16 times as
// many samples take a minute, and hold 12 GiB on the coordinator node. In a
// sunlit scene of foliage, 4 times as many samples lower the noise of a pass
// by 2% more.

// The rounds of a learning phase. A round is guided by the field of the round
// before it, so a round finds light that the one before it found rarely. Each
// round lowers the noise of a pass a little more, without more memory, since
// the coordinator node trains on one round's samples at a time. In ALab at 4K,
// 2 rounds lower it by 6% and take 1 s, 4 rounds by 10% in 2 s, and 8 rounds by
// 13% in 4 s. At equal time, 4 rounds instead of 2 give ALab 3% to 4% less
// noise from 64 to 1024 passes, and the sunlit room 2% more at 64 passes and
// 2% less at 1024.
inline constexpr RoundCount kLearningRounds(4);

// The passes of each round, through each camera. Twice the passes learn as
// much as twice the rounds, and the coordinator node holds twice the samples.
inline constexpr base::quantity::PassCount kLearningPasses(4);

// One pixel of the small image stands for kLearningStride × kLearningStride
// pixels of the product's image. 4 times the pixels learn as much as 4 times
// the passes, and hold 4 times the samples too. The display shows the small
// image until the image tiles arrive, and a small one comes early.
inline constexpr std::int32_t kLearningStride = 4;

// The first pass of a learning phase. A film counts at most 2^24 passes, so
// no pass of an image has this number or a larger one.
inline constexpr base::quantity::PassIndex kLearningFirstPass(1U << 24U);

// The channels of each pixel of a small image that a render node sends: X, Y
// and Z, the light as a film holds it, then the alpha, as the color of a
// film holds them (include/umbra/contract/product/render_vars.h).
inline constexpr base::quantity::ChannelCount kSmallImageChannels(4);

// The most bounces of a path that keep a light sample. A path that bounces
// more goes on, and keeps no sample of its later bounces, whichever device or
// thread traces it.
inline constexpr std::uint32_t kMostSampledBounces = 8;

// The light that reached a surface along one direction, as a bounce of a
// path found it in a learning phase.
struct LightSample {
  // The point of the surface where the bounce was.
  base::math::Pointf<base::math::World> position;
  // The direction the bounce went in, toward where the light came from. Of
  // unit length.
  base::math::Vectorf<base::math::World> direction;
  // The light that came back along `direction`: its radiance, the mean of
  // the path's four wavelengths. At least 0, and finite.
  float light = 0.0F;
  // The density per steradian with which the bounce drew `direction`. Above
  // 0, and finite.
  float density = 0.0F;
  // How far the light came from: to the surface that the bounce's ray met,
  // or infinity for light from no surface, such as a dome's.
  base::quantity::Meters<float> distance{0.0F};

  friend bool operator==(const LightSample&, const LightSample&) = default;
};

// How far the squared length of a light sample's direction may lie from 1.
inline constexpr float kUnitTolerance = 1e-3F;

// Whether `sample` keeps the rules of LightSample: every number finite but
// the distance, the light at least 0, the density above 0, the distance above
// 0, and the direction of unit length within kUnitTolerance. A device calls
// it on the hot path. It is single-source
// (include/umbra/base/core/single_source.h). A NaN fails every comparison, so
// a distance that is NaN is not above 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsLightSample(
    const LightSample& sample) UMBRA_NONBLOCKING {
  const float off_unit =
      base::math::Dot(sample.direction, sample.direction) - 1.0F;
  return base::math::IsFinite(sample.position) &&
         base::math::IsFinite(sample.direction) &&
         off_unit >= -kUnitTolerance && off_unit <= kUnitTolerance &&
         base::math::IsFinite(sample.light) && sample.light >= 0.0F &&
         base::math::IsFinite(sample.density) && sample.density > 0.0F &&
         sample.distance.Value() > 0.0F;
}

// The small image that a learning phase traces of a product's `image`: one
// pixel in kLearningStride across and down, rounded up, of the resolution
// and of the data window. The camera's aperture conforms to it as to the
// image.
[[nodiscard]] product::Image LearningImage(const product::Image& image);

// The pass of round `round` numbered `pass` within the round, from 0.
[[nodiscard]] base::quantity::PassIndex LearningPass(
    RoundIndex round, base::quantity::PassIndex pass);

// Whether the small images of a learning phase are shown.
enum class ImageUse : std::uint8_t {
  // Nothing shows them: the devices keep no pixel of them.
  kNone,
  // The coordinator node's display shows them: the render node sends each
  // camera's small image after each round.
  kDisplay,
};

// What a render node's devices do next in a frame's learning phase.
struct GuidanceStep {
  // What the step is.
  enum class Kind : std::uint8_t {
    // Trace a round: render the small image of each product of `products`,
    // kLearningPasses passes each, with `field`, and send the light samples.
    kTrace,
    // The learning phase is over: render the frame's products with `field`.
    kRender,
    // Leave the learning phase at once, with no field. The render node
    // leaves, or its render halts.
    kStop,
  };
  Kind kind = Kind::kStop;
  // The steps given before this one and this one. A device asks for the
  // step after the last one it took.
  StepCount number;
  // The round to trace, for kTrace.
  RoundIndex round;
  // The products whose cameras a round traces, by index, for kTrace.
  std::span<const base::quantity::ProductIndex> products;
  // The guiding field, as the bytes that Open PGL exported, or empty for
  // none. The bytes stay valid until the frame ends.
  std::span<const std::byte> field;
  // Whether a round sends its small images, for kTrace.
  ImageUse images = ImageUse::kNone;
};

// What the devices of a render node ask in a frame's learning phase, and
// where their light samples go. The network side of the render node
// implements it (see the file's description). It is thread-safe: each
// device's thread calls it.
class FrameGuidance {
 public:
  FrameGuidance() = default;
  FrameGuidance(const FrameGuidance&) = delete;
  FrameGuidance& operator=(const FrameGuidance&) = delete;
  FrameGuidance(FrameGuidance&&) = delete;
  FrameGuidance& operator=(FrameGuidance&&) = delete;
  virtual ~FrameGuidance() = default;

  // The step after the first `done` steps, waiting until there is one.
  // Once a step is kRender or kStop, every later call gives it again.
  [[nodiscard]] virtual GuidanceStep Await(StepCount done) = 0;

  // Sends `samples`, traced in round `round`. `traced` counts the passes of
  // the round traced so far, these included, over every camera. A device
  // traces a pass in parts, so it counts the parts traced, in whole passes,
  // rounded down.
  virtual void Send(RoundIndex round, std::vector<LightSample> samples,
                    base::quantity::PassCount traced) = 0;

  // Sends the small image of the camera of product `product`, once round
  // `round` is traced, and before Traced says so, in a round for a display
  // (ImageUse::kDisplay). `pixels` holds kSmallImageChannels floats for each
  // pixel of the small image's data window, row by row from its top left:
  // the mean of the passes of every round traced so far.
  virtual void Show(RoundIndex round, base::quantity::ProductIndex product,
                    std::vector<float> pixels) = 0;

  // Says that every pass of round `round` is traced, `passes` of them, and
  // that every one of its samples is sent.
  virtual void Traced(RoundIndex round, base::quantity::PassCount passes) = 0;

  // Stops the learning phase: every Await gives kStop from now on.
  virtual void Stop() = 0;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
