// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The denoise of a render product's color. Open Image Denoise
// (`umbra::base::bridge::oidn`) computes the denoised color from the color, the
// albedo and the normal. It denoises the whole image, once the devices have
// rendered it. It runs on OIDN's CUDA device on a GPU of the render, or on
// OIDN's CPU device. The CPU device's arena takes the process's oneTBB threads
// (docs/adr/0001-onetbb-thread-pool.md).
//
// Why a render is noisy. A pixel's color is a Monte Carlo estimate: the mean
// of N samples of the radiance through the pixel. Radiance is the flux a ray
// carries per unit projected area and per unit solid angle, in W/(m²·sr) (see
// include/umbra/render/frontend/delegate/light.h). Monte Carlo is in
// include/umbra/render/backend/sampler/sampler.h. The estimate is unbiased, but
// its standard deviation falls only as σ/√N. Here σ is the standard deviation
// of one sample. Halving the noise takes four times the samples. At the samples
// per pixel a render can afford, neighboring pixels that should be alike differ
// by that random error. The eye sees the error as grain.
//
// What a denoiser does. A denoiser estimates, from the noisy image, the image
// the render converges to as N → ∞. Each output pixel is a weighted average
// of the noisy pixels around it. The weights keep apart what the scene keeps
// apart: a shadow's edge, a texture's detail, a silhouette. The weights
// average what is the same surface under the same light. The denoiser trades
// the estimate's variance for bias. The denoised pixel is not an unbiased
// estimate of the pixel's value. Its error is detail smoothed away, or a
// blotch where the noise was too strong. That error shrinks as N grows, but
// not to 0 the way the variance does. So the denoised color is a render var
// of its own, beside the color, never in its place.
//
// A learned denoiser. Open Image Denoise's filters are convolutional neural
// networks. They are trained on pairs of renders of many scenes: one at few
// samples per pixel, one converged. Training sets the network's weights so
// that, given the noisy image, the network predicts the converged one. At a
// render, the network runs once over the image. It knows nothing of the scene
// but what its input images show. Each output pixel depends on the input
// pixels within the network's receptive field, many pixels wide. So the
// image is denoised whole, never while the passes render. The devices first
// render every sample pass, and their films are merged.
//
// Why albedo and normal help. The color mixes two things that a denoiser
// treats differently:
//
// - the surface's own detail (its texture, its geometric edges), which must
//   stay sharp;
// - the light that reaches the surface, whose noise must be averaged away.
//
// The albedo is the diffuse reflectance of the first hit. The normal is the
// first hit's shading normal, in world space. Both are auxiliary features of
// the first hit only. They hold the texture and the edges with none of the
// lighting. So they converge in far fewer samples than the color. Their only
// noise comes from what a pixel's samples see differently: antialiasing at
// an edge, depth of field, motion blur. With them, the network tells a
// texture's detail from noise, since the detail is present in the albedo and
// the noise is not. It tells a crease, present in the normal, from a lighting
// blotch. Cross-bilateral filtering has the same idea: its weights compare
// such features rather than the noisy color. OIDN learns the filter instead.
//
// Clean auxiliary images. The color filter is told that its albedo and normal
// are noise-free (OIDN's cleanAux). So the filter trusts them fully and keeps
// their detail. For that to hold, a prefilter first denoises each of them. A
// prefilter is a filter of its own, whose only input is that image. The color
// filter runs in HDR mode, since the color is radiance, unbounded above. It is
// not a display value in [0, 1]. The color filter runs at high quality, the
// slowest of OIDN's networks, since a render product is written once. OIDN
// filters three channels. The color's alpha, its coverage, is copied, not
// denoised.
//
// Sources:
// - Intel, "Intel Open Image Denoise", https://www.openimagedenoise.org;
//   the RT filter, its prefiltering of the auxiliary images and its
//   cleanAux and hdr parameters.
// - Chakravarty R. Alla Chaitanya, Anton S. Kaplanyan, Christoph Schied,
//   Marco Salvi, Aaron Lefohn, Derek Nowrouzezahrai and Timo Aila,
//   "Interactive Reconstruction of Monte Carlo Image Sequences using a
//   Recurrent Denoising Autoencoder", ACM Transactions on Graphics 36(4)
//   (SIGGRAPH), 2017, doi:10.1145/3072959.3073601. It gives the first
//   hit's auxiliary features (albedo, normal) as a learned denoiser's
//   input.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// A GPU that a render uses, on which the render may denoise its products.
struct Gpu {
  // The GPU's CUDA ordinal.
  base::identity::CudaOrdinal cuda_ordinal{};
  // umbra's name for the GPU ("gpu0").
  std::string name;
};

// Where a denoiser runs: a GPU, or the CPU.
struct DenoiseDevice {
  // The CUDA ordinal of the GPU; none for the CPU.
  std::optional<base::identity::CudaOrdinal> cuda_ordinal;
  // umbra's name for the GPU ("gpu0"); empty for the CPU.
  std::string name;
};

// Chooses where the products' color is denoised among the render's GPUs. The
// choice is the GPU of the lowest CUDA ordinal, or the CPU when `gpus` is
// empty. One device denoises every product, so the choice is stable across
// frames.
[[nodiscard]] DenoiseDevice DenoiseDeviceOf(std::span<const Gpu> gpus);

// The images of a denoise, in float32, over the same width × height pixels.
// The pixels run row by row from the top left. The caller owns every span.
// Each span holds exactly width × height pixels of its channels, or Denoise
// fails.
struct DenoiseImages {
  // The pixels of a row, then the rows, each above 0: the size of the
  // product's data window.
  base::math::Vector2i<base::math::Raster> size;
  // The noisy color, RGBA. RGB is linear ACEScg radiance, unbounded above.
  // The alpha is the coverage, in [0, 1].
  std::span<const float> color;
  // The albedo, RGB: the diffuse reflectance of the first hit, in [0, 1].
  // The albedo is noisy too, as a pixel's samples may see different surfaces.
  std::span<const float> albedo;
  // The normal, RGB: the shading normal of the first hit, in world space.
  // Each component is in [-1, 1]. The normal is noisy as the albedo is.
  std::span<const float> normal;
  // The denoised color, RGBA. Its alpha is the color's, copied.
  std::span<float> output;
};

// A denoiser: an OIDN device and its filters. Creating the device and its
// filters is costly, so a denoiser is created once and reused for every
// denoise. Each denoise runs three RT filters:
//
// 1. A prefilter denoises the albedo.
// 2. A prefilter denoises the normal.
// 3. The color filter denoises the color, as an HDR image at high quality,
//    with those clean auxiliary images.
//
// The denoiser's buffers live in the device's memory. The denoiser
// reallocates them only when the size of the images changes. One denoise
// runs at a time. The denoiser returns its errors and never prints them.
class Denoiser {
 public:
  // Creates a denoiser on `device`. Fails with kUnavailable, with OIDN's
  // cause, when OIDN cannot create the device or its filters.
  [[nodiscard]] static std::expected<std::unique_ptr<Denoiser>,
                                     base::core::Error>
  Create(const DenoiseDevice& device);

  Denoiser(const Denoiser&) = delete;
  Denoiser& operator=(const Denoiser&) = delete;
  Denoiser(Denoiser&&) = delete;
  Denoiser& operator=(Denoiser&&) = delete;
  ~Denoiser();

  // Denoises `images` into their output. Each of the three filters counts a
  // third of width × height pixels into `progress`. Fails with kInternal
  // when width or height is not above 0, or a span of `images` does not hold
  // width × height pixels. Otherwise fails with OIDN's cause: kUnavailable
  // when memory runs out or the hardware is not supported, kInternal for
  // anything else.
  [[nodiscard]] std::expected<void, base::core::Error> Denoise(
      const DenoiseImages& images, base::diagnostic::ProgressPhase& progress);

  // The denoiser's state: the OIDN device, filters and buffers. denoiser.cc
  // defines it, so that no OIDN type reaches this header.
  struct State;

  // Takes `state`, whose filters are created. Create is the way to build a
  // denoiser. This constructor is public only for std::make_unique.
  explicit Denoiser(std::unique_ptr<State> state);

 private:
  // Never null.
  std::unique_ptr<State> state_;
};

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
