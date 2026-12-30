// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Owners of what Open Image Denoise (OIDN) hands out, and the calls that
// umbra's denoiser makes through them.
// include/umbra/coordinator/image/denoiser.h says what denoising is, and what
// its images and parameters mean.
//
// The three objects. OIDN works with three kinds of object:
// - An OIDN device is where the denoising runs: the CPU, or a GPU. It is OIDN's
//   own idea of a device, and not one of umbra's devices.
// - A buffer is memory on an OIDN device. An image is copied into a buffer
//   before it is denoised, and out of one after.
// - A filter does the work. It is a trained neural network, such as "RT", the
//   one for ray traced images.
//
// For example, the filter of the color takes three images and gives one:
//
//   color ──────▶ buffer ─┐
//   albedo ─────▶ buffer ─┼─▶ filter ──▶ buffer ──▶ denoised color
//   normals ────▶ buffer ─┘
//                  (all on one OIDN device)
//
// A filter has named places for its images ("color", "albedo", "normal",
// "output") and for its parameters ("hdr", "cleanAux", "quality"). Setting one
// has no effect by itself. The filter takes all of them at once when it is
// committed, and uses them when it executes.
//
// Errors. A call to OIDN does not say whether it failed. OIDN records the first
// error on the OIDN device, for the device and for all that was made through
// it. Device::Check returns that error and clears it. So the caller makes a few
// calls, then checks once.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::oidn {

// An OIDN device, released when it is destroyed. Its output is off. Check
// returns its errors, and OIDN never prints them.
class UMBRA_OWNER Device {
 public:
  // Creates and commits OIDN's CPU device, with `threads` threads, or as many
  // as oneTBB has when none. Its threads are left unpinned, so its arena takes
  // the process's oneTBB threads (docs/adr/0001-onetbb-thread-pool.md). Fails
  // with kUnavailable when OIDN cannot create it, with OIDN's cause.
  [[nodiscard]] static std::expected<Device, core::Error> CreateCpu(
      std::optional<machine::CpuCount> threads);

  // Creates and commits OIDN's CUDA device on the GPU of CUDA ordinal
  // `ordinal`. OIDN takes the ordinal as an int. The device runs on the
  // GPU's default stream. Fails as CreateCpu does.
  [[nodiscard]] static std::expected<Device, core::Error> CreateCuda(
      identity::CudaOrdinal ordinal);

  // Fails with the error OIDN recorded for the device since the last check.
  // The error may come from the device or from what was made through it.
  // The message names `what` as the failed action:
  // "Open Image Denoise: cannot <what>: <message>". The code is kUnavailable
  // when memory ran out or the hardware is not supported, and kInternal
  // otherwise.
  [[nodiscard]] std::expected<void, core::Error> Check(
      std::string_view what) const;

  // The number of threads of a CPU device, as OIDN chose it at the commit.
  // It is for the debug log only.
  [[nodiscard]] int threads() const;

 private:
  // Buffers and filters are created on the device's handle.
  friend class Buffer;
  friend class Filter;

  // Releases `device`, OIDN's.
  static void Release(void* device);

  // Owns `device`, a handle OIDN created. CreateCpu and CreateCuda commit
  // it.
  explicit Device(void* device) : handle_(device) {}

  // OIDN's device, whose type only the bridge's sources see.
  core::HandleOwner<void* UMBRA_NULLABLE, &Device::Release> handle_;
};

// Bytes in the memory of an OIDN device, released when it is destroyed. Its
// OIDN device reports the errors of its creation, writes and reads.
class UMBRA_OWNER Buffer {
 public:
  // No buffer.
  Buffer() = default;

  // Creates a buffer of `size`, uninitialized, in the memory of `device`.
  // Returns no buffer when the device cannot allocate it. OIDN takes the
  // size as a size_t of bytes.
  [[nodiscard]] static Buffer Create(const Device& device,
                                     quantity::Bytes size);

  // Whether it holds no buffer.
  [[nodiscard]] bool IsEmpty() const { return handle_.get() == nullptr; }

  // Copies `values` to the start of the buffer, and waits for the copy to
  // end. `values` must fit the buffer.
  // NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
  void Write(std::span<const float> values);

  // Copies the start of the buffer into `values`, and waits for the copy to
  // end. `values` must not be larger than the buffer.
  void Read(std::span<float> values) const;

 private:
  // A filter binds the buffer's handle as an image.
  friend class Filter;

  // Releases `buffer`, OIDN's.
  static void Release(void* buffer);

  // Owns `buffer`, a handle OIDN created.
  explicit Buffer(void* buffer) : handle_(buffer) {}

  // OIDN's buffer, whose type only the bridge's sources see.
  core::HandleOwner<void* UMBRA_NULLABLE, &Buffer::Release> handle_;
};

// The format of a pixel of a filter's image.
enum class ImageFormat : std::uint8_t {
  // Three float32: RGB, or XYZ.
  kFloat3,
};

// The quality of a filter, traded against its speed. A higher quality is
// slower, and keeps more of the image's detail.
enum class Quality : std::uint8_t {
  // OIDN's default for the filter.
  kDefault,
  // The fastest, for interactive previews.
  kFast,
  // Between fast and high.
  kBalanced,
  // The most faithful, for final frames.
  kHigh,
};

// An image of a filter: `width` × `height` pixels of `format`, row by row,
// from the start of `buffer`. The image is none when `buffer` is null.
struct Image {
  // The buffer that holds the pixels, not owned. Null unbinds the image.
  const Buffer* UMBRA_NULLABLE buffer = nullptr;
  // The format of each pixel.
  ImageFormat format = ImageFormat::kFloat3;
  // The width of the image, in pixels.
  std::size_t width = 0;
  // The height of the image, in pixels.
  std::size_t height = 0;
  // The bytes from one pixel's start to the next. 0 packs the pixels. 16
  // bytes read the RGB of RGBA float32 pixels, and skip the alpha. OIDN
  // takes the stride as a size_t of bytes.
  quantity::Bytes pixel_stride{0};
};

// The function a filter calls, on OIDN's threads, as it progresses:
// - `user`: what SetProgressMonitor was given;
// - `fraction`: the share of the filter's work done, from 0 to 1.
// It returns whether the filter goes on. It must neither allocate nor
// lock.
using ProgressMonitor = bool (*)(void* UMBRA_NULLABLE user, double fraction)
    [[clang::nonblocking]];

// A filter on an OIDN device, released when it is destroyed. Its device
// reports the errors of its creation, its parameters, its commit and its
// execution. A parameter or an image that is set takes effect at the next
// Commit.
class UMBRA_OWNER Filter {
 public:
  // No filter.
  Filter() = default;

  // Creates a filter of OIDN's type `type` ("RT") on `device`. Returns no
  // filter when the device cannot create it.
  [[nodiscard]] static Filter Create(const Device& device, const char* type);

  // Sets the bool parameter `name` ("hdr") to true.
  // NOLINTBEGIN(readability-make-member-function-const): they change the
  // filter.
  void Enable(const char* name);

  // Sets the filter's quality.
  void SetQuality(Quality quality);

  // Calls `monitor` with `user` as it progresses.
  void SetProgressMonitor(ProgressMonitor monitor, void* UMBRA_NULLABLE user);

  // Binds the image `name` ("color", "output") to `image`. The image's
  // buffer outlives the binding.
  void SetImage(const char* name, const Image& image);

  // Commits the parameters and images set since the last commit.
  void Commit();

  // Runs the filter, and waits for it to finish.
  void Execute();
  // NOLINTEND(readability-make-member-function-const)

 private:
  // Releases `filter`, OIDN's.
  static void Release(void* filter);

  // Owns `filter`, a handle OIDN created.
  explicit Filter(void* filter) : handle_(filter) {}

  // OIDN's filter, whose type only the bridge's sources see.
  core::HandleOwner<void* UMBRA_NULLABLE, &Filter::Release> handle_;
};

}  // namespace umbra::base::bridge::oidn

UMBRA_ASSUME_NONNULL_END
