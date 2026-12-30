// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The denoiser: it removes the noise from the color of a render product, once
// the image is whole. The result is the denoised color, a render var of its own
// (include/umbra/contract/product/render_vars.h). This file owns what denoising
// is, and what the images are that help it, the denoise features.
//
// The problem. A pixel's color is the mean of many samples. Each sample is a
// random try at the light that the pixel receives, so the mean is a little too
// high or a little too low, by chance. Two pixels of one evenly lit wall then
// come out different, and the eye sees grain. That is noise. It fades slowly:
// halving it takes four times the samples
// (include/umbra/render/backend/sampler/sampler.h). At the number of samples
// that a render has time for, some noise is often left.
//
// What denoising does. The errors of neighboring pixels are by chance too, some
// up and some down. So a mean over several pixels of the same wall holds less
// error than each pixel alone. Denoising replaces each pixel by a blend of
// similar pixels near it.
//
// The word "similar" is the hard part. Below is a row of 8 pixels of one color
// channel. A dark wall, whose true value is 2, meets a bright one, whose true
// value is 8:
//
//                               dark wall      │    bright wall
//   true value             2    2    2    2    │  8    8    8    8
//   noisy render           1    3    2    2    │  9    6    8    9
//   mean of all neighbors  2.0  2.0  2.3  4.3  │  5.7  7.7  7.7  8.5
//   mean within the wall   2.0  2.0  2.3  2.0  │  7.5  7.7  7.7  8.5
//
// The two last rows give each pixel the mean of itself and of the pixels beside
// it. The third row takes them all. It smooths the walls, and also smears the
// edge between them: 4.3 and 5.7 belong to neither wall. The fourth row stops
// at the edge, so the edge stays sharp. A good denoiser has to know where to
// stop, and it sees only the noisy image. A step from one pixel to the next may
// be a real edge, or noise.
//
// Denoise features. Two other images show where the real edges are. Both
// describe the first hit, the first surface that a camera's ray meets:
//
// - The albedo is the share of the light that the surface sends back, for red,
//   green and blue. It shows the textures, such as the letters on a poster.
// - The normal is the direction that the surface faces. It shows the shapes,
//   such as the corner where two walls of the same color meet.
//
// Neither depends on the light that reaches the surface, which is where most of
// the noise comes from. So the two are far cleaner than the color after the
// same samples. A step in the color that is also in the albedo or in the normal
// is likely an edge. A step in the color alone is likely noise, or a shadow.
//
// The denoise features keep a little noise of their own. The rays of one pixel
// may meet different surfaces: at the edge of an object, out of focus, or on
// something that moves. So each of the two images is denoised first, on its
// own. That step is the prefilter, and it gives the clean images that the
// denoise of the color uses.
//
// How the denoiser learned to blend. umbra uses Open Image Denoise (OIDN),
// Intel's library. No person wrote its rule for which pixels are similar. The
// rule is a neural network: a long calculation, always the same steps, with
// very many constants in it, its weights. The weights come from training, which
// Intel did before it released the library:
//
// 1. Take two renders of the same view: a noisy one with few samples, and a
//    clean one with very many.
// 2. Run the network on the noisy render, and compare the result with the clean
//    render.
// 3. Change the weights a little, so that the result comes closer.
// 4. Repeat, over many images.
//
// umbra only runs the network, with the weights that the library ships. The
// network is convolutional: it works in many layers, and each layer computes a
// pixel's new numbers from a square of 3 × 3 pixels of the layer before. Some
// layers halve the image, so that their 3 × 3 pixels span more of it. After all
// the layers, one pixel of the result depends on about 200 × 200 pixels of the
// render.
//
// That is why the denoise waits for the whole image. It runs once per product,
// after the coordinator node, the process that directs the render, has folded
// the last sample of every pixel into the product film
// (include/umbra/contract/film/film_layout.h).
//
// The three filters. In OIDN, a filter is a network with its settings and its
// images. One denoise runs three:
//
//   noisy albedo ──▶ prefilter ──▶ clean albedo ──┐
//   noisy normal ──▶ prefilter ──▶ clean normal ──┼─▶ color filter ──▶ denoised
//   noisy color ──────────────────────────────────┘                    color
//
// The color filter has three settings:
//
// - Its albedo and normal are clean (cleanAux). The filter then follows them
//   fully, and keeps all their detail. Any noise in them would also show in the
//   result, which is why the prefilters run first.
// - Its color is HDR (high dynamic range): light with no upper bound, and not a
//   value from 0 to 1 for a screen.
// - Its quality is high, the one that OIDN advises for final images.
//
// What the result is not. A denoised pixel is a good guess, and not a
// measurement. The mean of a pixel's samples is wrong only by chance, and more
// samples bring it to the true value. The denoiser may be wrong in another way:
// it can smooth away a faint detail that looked like noise, or leave a blotch
// where the noise was too strong. So it gives up exactness for smoothness. For
// that reason the denoised color is a var beside the color, and never replaces
// it.
//
// Two more things set the denoised color apart from the color:
//
// - OIDN takes a negative number in the color as 0, and gives none back. The
//   color may hold one, for a color outside ACEScg's triangle
//   (include/umbra/base/colorimetry/colorimetry.h).
// - A filter works on three channels. The alpha, the share of the pixel that is
//   covered, is copied from the color.
//
// Where it runs. OIDN can run on a GPU or on the CPU, and a Denoiser is made
// for either. The coordinator node has no render devices
// (docs/adr/0035-only-the-render-node-renders.md), and makes its Denoiser on
// the CPU (src/coordinator/run/frame_write.h). `umbra denoise`, which denoises
// the frames on disk, makes one on the CPU too
// (include/umbra/denoise/denoise.h), or one on each GPU that its
// --devices names. On the CPU, OIDN works on the threads of oneTBB, the pool
// that all of umbra shares
// (docs/adr/0001-onetbb-thread-pool.md).
//
// Sources:
// - Intel, "Intel Open Image Denoise", https://www.openimagedenoise.org;
//   the RT filter, its prefiltering of the auxiliary images, and its
//   cleanAux, hdr and quality parameters.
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
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// A GPU that a denoiser may run on.
struct Gpu {
  // The number that CUDA, NVIDIA's interface to its GPUs, gives the GPU.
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
  // On the CPU, how many threads OIDN runs: one per logical CPU that the
  // process runs on. None for as many as oneTBB has.
  std::optional<base::machine::CpuCount> threads;
};

// Chooses where a denoiser runs: on the GPU of `gpus` with the lowest CUDA
// ordinal, or on the CPU when `gpus` is empty. The order of `gpus` does not
// matter. The coordinator node gives no GPU, so its denoiser runs on the CPU.
[[nodiscard]] DenoiseDevice DenoiseDeviceOf(std::span<const Gpu> gpus);

// The images of one denoise: three that it reads and one that it writes. All
// cover the same width × height pixels, row by row from the top left. The
// caller owns their memory. Denoise fails when a span does not hold exactly
// width × height pixels of its channels.
struct DenoiseImages {
  // The width and the height in pixels, each above 0. They are those of the
  // product's data window, the pixels that the product holds
  // (include/umbra/contract/product/image.h).
  base::math::Vector2i<base::math::Raster> size;
  // The noisy color, four floats per pixel. The first three are the light in
  // ACEScg, with no upper bound. The fourth is the alpha, the share of the
  // pixel that is covered, from 0 to 1.
  std::span<const float> color;
  // The noisy albedo of the first hit, three floats per pixel, for red, green
  // and blue. Each is from 0 to 1.
  std::span<const float> albedo;
  // The noisy normal of the first hit, three floats per pixel, x, y and z in
  // world space. Each is from −1 to 1. It is the mean of the geometric normals
  // that the pixel's samples meet, and may be shorter than 1.
  std::span<const float> normal;
  // Where the denoised color goes, laid out as the color. Its alpha is the
  // color's.
  std::span<float> output;
};

// The denoiser: the OIDN device, where OIDN computes, and the three filters.
// Making them is slow, so a run makes one Denoiser and uses it for every
// product.
//
// The denoiser copies the images into memory of its own on the OIDN device. It
// allocates that memory again only when the size of the images changes. One
// denoise runs at a time. The denoiser returns its errors and never prints
// them.
class Denoiser {
 public:
  // Creates a denoiser on `device`. Fails with OIDN's cause when OIDN cannot
  // create the device or its filters: kUnavailable when OIDN gives no reason,
  // when memory runs out or when the hardware is not supported, and kInternal
  // for anything else.
  [[nodiscard]] static std::expected<std::unique_ptr<Denoiser>,
                                     base::core::Error>
  Create(const DenoiseDevice& device);

  Denoiser(const Denoiser&) = delete;
  Denoiser& operator=(const Denoiser&) = delete;
  Denoiser(Denoiser&&) = delete;
  Denoiser& operator=(Denoiser&&) = delete;
  ~Denoiser();

  // Denoises `images` into their output, and waits for the result. It counts
  // width × height pixels into `progress` in all. Fails:
  // - with kInternal, when the width or the height is not above 0, or when a
  //   span of `images` does not hold width × height pixels;
  // - with OIDN's cause, when OIDN fails: kUnavailable when memory runs out or
  //   the hardware is not supported, and kInternal for anything else.
  [[nodiscard]] std::expected<void, base::core::Error> Denoise(
      const DenoiseImages& images, base::diagnostic::ProgressPhase& progress);

  // The denoiser's state: the OIDN device, filters and buffers. denoiser.cc
  // defines it, so that no OIDN type reaches this header.
  struct State;

  // Takes `state`, whose filters exist. Callers use Create instead. This
  // constructor is public only for std::make_unique.
  explicit Denoiser(std::unique_ptr<State> state);

 private:
  // Never null.
  std::unique_ptr<State> state_;
};

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
