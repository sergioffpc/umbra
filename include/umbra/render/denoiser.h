// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The denoise of a render product's color from its albedo and normal, on
// the whole image, once the devices have rendered it, through Open Image
// Denoise (`umbra::ext::oidn`), into the denoised color. It runs on OIDN's
// CUDA device on a GPU of the render, or on its CPU device, whose arena
// takes the process's oneTBB threads (docs/adr/0001-onetbb-thread-pool.md).
//
// Why a render is noisy. A pixel's color is a Monte Carlo estimate: the mean
// of N samples of the radiance through the pixel, the flux a ray carries per
// unit projected area and solid angle, in W/(m²·sr) (see src/delegate/light.h;
// Monte Carlo in include/umbra/device/sampler.h). The estimate is unbiased, but
// its standard deviation falls only as σ/√N, with σ the standard deviation of
// one sample: halving the noise takes four times the samples. At the
// samples per pixel a render can afford, neighbouring pixels that should
// be alike differ by that random error, which the eye sees as grain.
//
// What a denoiser does. It estimates, from the noisy image, the image the
// render would converge to with N → ∞: each output pixel is a weighted
// average of the noisy pixels around it, with weights that keep apart what
// the scene keeps apart (a shadow's edge, a texture's detail, a silhouette)
// and average what is the same surface under the same light. It trades the
// estimate's variance for bias: the denoised pixel is no longer an unbiased
// estimate of the pixel's value, and the error it makes (detail smoothed
// away, a blotch where the noise was too strong) does not shrink to 0 as N
// grows the way variance does, though it gets smaller. That is why the
// denoised color is a render var of its own, beside the color, never in its
// place.
//
// A learned denoiser. Open Image Denoise's filters are convolutional neural
// networks trained on pairs of renders of many scenes: one at few samples
// per pixel, one converged. Training sets the weights of the network so
// that, given the noisy image, it predicts the converged one; at a render,
// the network runs once over the image, with no knowledge of the scene but
// what its input images show. Each output pixel depends on the input pixels
// within the network's receptive field, many pixels wide, so the image is
// denoised whole, once the devices have rendered every sample pass and
// their films are merged, never while the passes render.
//
// Why albedo and normal help. The color mixes two things a denoiser must
// treat differently: the surface's own detail (its texture, its geometric
// edges), which must be kept sharp, and the light reaching it, whose noise
// must be averaged away. The albedo (the diffuse reflectance of the first
// hit) and the normal (its shading normal, in world space) are auxiliary
// features of the first hit only: they hold the texture and the edges with
// none of the lighting, and so converge in far fewer samples than the
// color, their only noise coming from what a pixel's samples see differently
// (antialiasing at an edge, depth of field, motion blur). With them, the
// network can tell a texture's detail, present in the albedo, from noise,
// absent there, and a crease, present in the normal, from a lighting blotch.
// This takes the idea of cross-bilateral filtering, whose weights compare
// such features rather than the noisy color, into a learned filter.
//
// Clean auxiliary images. The color filter is told its albedo and normal
// are noise-free (OIDN's cleanAux), which lets it trust them fully and keep
// their detail; for that to hold, each is first denoised by a filter of its
// own (a prefilter), whose only input is that image. The color filter runs
// in HDR mode, since the color is radiance, unbounded above, rather than a
// display value in [0, 1]; at high quality, the slowest of OIDN's networks,
// as a render product is written once. OIDN filters three channels: the
// color's alpha, its coverage, is copied, not denoised.
//
// Sources:
// - Intel, "Intel Open Image Denoise", https://www.openimagedenoise.org;
//   the RT filter, its prefiltering of the auxiliary images and its
//   cleanAux and hdr parameters.
// - Chakravarty R. Alla Chaitanya, Anton S. Kaplanyan, Christoph Schied,
//   Marco Salvi, Aaron Lefohn, Derek Nowrouzezahrai and Timo Aila,
//   "Interactive Reconstruction of Monte Carlo Image Sequences using a
//   Recurrent Denoising Autoencoder", ACM Transactions on Graphics 36(4)
//   (SIGGRAPH), 2017, doi:10.1145/3072959.3073601; the first hit's
//   auxiliary features (albedo, normal) as a learned denoiser's input.

#ifndef UMBRA_RENDER_DENOISER_H_
#define UMBRA_RENDER_DENOISER_H_

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// A GPU a render uses, on which it may denoise its products.
struct Gpu {
  // Its CUDA ordinal.
  int cuda_ordinal = 0;
  // umbra's name of it ("gpu0").
  std::string name;
};

// Where a denoiser runs: a GPU, or the CPU.
struct DenoiseDevice {
  // The CUDA ordinal of the GPU; none for the CPU.
  std::optional<int> cuda_ordinal;
  // umbra's name of the GPU ("gpu0"); empty for the CPU.
  std::string name;
};

// Where the products' color is denoised among the GPUs of the render: on
// the GPU of the lowest CUDA ordinal, else on the CPU when `gpus` is empty.
// One device denoises every product, so the choice is stable across frames.
[[nodiscard]] DenoiseDevice DenoiseDeviceOf(std::span<const Gpu> gpus);

// The images of a denoise, float32 over the same width × height pixels, row
// by row from the top left. The caller owns every span; they must hold
// exactly width × height pixels of their channels, or Denoise fails.
struct DenoiseImages {
  // The pixels of a row, above 0: the width of the product's data window.
  std::int32_t width = 0;
  // The rows, above 0: the height of the product's data window.
  std::int32_t height = 0;
  // The noisy color, RGBA: linear ACEScg radiance, unbounded above, and the
  // alpha, the coverage in [0, 1].
  std::span<const float> color;
  // The albedo, RGB: the diffuse reflectance of the first hit, in [0, 1],
  // noisy too, as each pixel's samples may see different surfaces.
  std::span<const float> albedo;
  // The normal, RGB: the shading normal of the first hit, in world space,
  // each component in [-1, 1], noisy as the albedo is.
  std::span<const float> normal;
  // The denoised color, RGBA: the color's alpha is copied.
  std::span<float> output;
};

// A denoiser: an OIDN device and its filters, created once and reused for
// every denoise, since creating the device and its filters is costly. Each
// denoise prefilters the albedo and the normal through an RT filter each,
// then filters the color through an RT filter for HDR images, at high
// quality, with those clean auxiliary images. Its buffers,
// in the device's memory, are reallocated only when the size of the images
// changes. One denoise runs at a time. Its errors are returned, never
// printed.
class Denoiser {
 public:
  // A denoiser on `device`. Fails with kUnavailable when OIDN cannot create
  // the device or its filters, with OIDN's cause.
  [[nodiscard]] static std::expected<std::unique_ptr<Denoiser>, core::Error>
  Create(const DenoiseDevice& device);

  Denoiser(const Denoiser&) = delete;
  Denoiser& operator=(const Denoiser&) = delete;
  Denoiser(Denoiser&&) = delete;
  Denoiser& operator=(Denoiser&&) = delete;
  ~Denoiser();

  // Denoises `images` into their output, counting the pixels of the three
  // filters into `progress`, a third of width × height each. Fails with
  // kInternal when the spans of `images` do not hold width × height pixels;
  // otherwise with OIDN's cause: kUnavailable when memory runs out or the
  // hardware is not supported, kInternal otherwise.
  [[nodiscard]] std::expected<void, core::Error> Denoise(
      const DenoiseImages& images, core::ProgressPhase& progress);

  // Where it denoises: umbra's name of its GPU ("gpu0"), or "cpu" when it
  // runs on every core of the host.
  [[nodiscard]] std::string_view device() const UMBRA_LIFETIMEBOUND;

  // Its state: the OIDN device, filters and buffers, defined in
  // denoiser.cc so that no OIDN type reaches this header.
  struct State;

  // Takes `state`, whose filters are created; Create is the way to build
  // one, and this is public only for std::make_unique.
  explicit Denoiser(std::unique_ptr<State> state);

 private:
  // Never null.
  std::unique_ptr<State> state_;
};

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_DENOISER_H_
