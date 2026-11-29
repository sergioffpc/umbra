// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Owners of what the CUDA runtime hands out: memory on a GPU, and streams.
// Each frees what it holds when it is destroyed, so that a failure halfway
// through a commit leaks nothing on the GPU. Part of the CUDA bridge
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// Every buffer counts itself, per GPU, as it is allocated, freed and
// written from the host, so that a device on a GPU can say the bytes it
// holds and those it uploaded (see include/umbra/device/commit_figures.h)
// without walking what it holds.

#ifndef UMBRA_EXT_CUDA_OWNERS_H_
#define UMBRA_EXT_CUDA_OWNERS_H_

#include <cuda.h>
#include <driver_types.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <utility>

#include "umbra/core/handle_owner.h"
#include "umbra/core/lazy_format.h"
#include "umbra/core/safety.h"
#include "umbra/ext/cuda/errors.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::cuda {

// What the DeviceBuffers of one GPU have counted since the process started.
struct BufferCounts {
  // The bytes they hold now: allocated, less those freed.
  std::uint64_t held_bytes = 0;
  // The bytes written into them from the host, by Write and Upload.
  std::uint64_t uploaded_bytes = 0;
};

// The most GPUs whose buffers are counted: those of a CUDA ordinal from 0
// to one below it. A buffer on a GPU past it is not counted.
inline constexpr int kMaxCountedGpus = 64;

// What the buffers on the GPU of CUDA ordinal `ordinal` counted; zeros for
// an ordinal not counted. Callable from any thread.
[[nodiscard]] BufferCounts CountsOf(int ordinal);

// Bytes in the memory of the current GPU, freed with it: the GPU it was
// allocated on must be current when it is freed. Empty when it holds none.
// A free that fails is logged as a warning. It counts its bytes into those
// of its GPU (CountsOf) while it holds them, and the bytes written into it
// from the host.
class UMBRA_OWNER DeviceBuffer {
 public:
  DeviceBuffer() = default;

  // `bytes` bytes on the current GPU, uninitialized; none for 0. Fails when
  // the GPU has not that much memory free.
  [[nodiscard]] static Result<DeviceBuffer> Allocate(std::size_t bytes);

  // A copy of `bytes`, uploaded on `stream`: queued, so `bytes` must live
  // until the stream has run the copy.
  [[nodiscard]] static Result<DeviceBuffer> Upload(
      std::span<const std::byte> bytes, cudaStream_t stream);

  // A copy of `values`, uploaded on `stream`, as Upload does.
  template <typename T>
  [[nodiscard]] static Result<DeviceBuffer> UploadOf(std::span<const T> values,
                                                     cudaStream_t stream) {
    return Upload(std::as_bytes(values), stream);
  }

  // Uploads `bytes` on `stream` at `offset`, within the buffer; fails,
  // writing nothing, when they would overrun it. Queued, as Upload is.
  // NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes,
                                   std::size_t offset, cudaStream_t stream);

  // Copies `source` on `stream` into the buffer at `offset`, within it,
  // from the GPU's memory to the GPU's memory; fails, copying nothing, when
  // it would overrun it.
  // NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
  [[nodiscard]] Result<void> CopyFrom(const DeviceBuffer& source,
                                      std::size_t offset, cudaStream_t stream);

  // Its address on the GPU; 0 when it is empty.
  [[nodiscard]] CUdeviceptr address() const { return memory_.get().address; }
  // Its size in bytes; 0 when it is empty.
  [[nodiscard]] std::size_t size() const { return memory_.get().size; }

 private:
  // The memory it holds: none when its address is 0.
  struct Memory {
    // Its address on the GPU.
    CUdeviceptr address = 0;
    // Its size in bytes.
    std::size_t size = 0;
    // The CUDA ordinal of the GPU it lies on, whose counts it is in.
    int ordinal = 0;

    bool operator==(const Memory&) const = default;
  };

  // Frees `memory`, and logs a failure.
  static void Free(Memory memory);

  // Takes `memory`, which it frees.
  explicit DeviceBuffer(Memory memory) : memory_(memory) {}

  // The memory, freed with the buffer.
  core::HandleOwner<Memory, &DeviceBuffer::Free> memory_;
};

// Uploads `values` on `stream` in place of what `buffer` holds, into new
// memory; `buffer` is left as it was when the upload fails.
template <typename T>
[[nodiscard]] Result<void> Replace(DeviceBuffer& buffer,
                                   std::span<const T> values,
                                   cudaStream_t stream) {
  return DeviceBuffer::UploadOf(values, stream)
      .transform([&](DeviceBuffer uploaded) { buffer = std::move(uploaded); });
}

// A stream of the current GPU that does not wait for the default stream,
// destroyed with it, or by Destroy. A destroy that fails in the destructor
// is logged as a warning.
class UMBRA_OWNER Stream {
 public:
  Stream() = default;

  // A stream of the current GPU. `what` is formatted only when it fails.
  [[nodiscard]] static Result<Stream> Create(const core::LazyFormat& what);

  // As above, with `what` formatted with `args` only when it fails.
  template <typename... Args>
  [[nodiscard]] static Result<Stream> Create(std::format_string<Args...> what,
                                             const Args&... args) {
    return Create(core::LazyFormat(what.get(), std::make_format_args(args...)));
  }

  // Destroys the stream now, if it holds one, and fails as the runtime
  // does. `what` is formatted only when it fails.
  [[nodiscard]] Result<void> Destroy(const core::LazyFormat& what);

  // As above, with `what` formatted with `args` only when it fails.
  template <typename... Args>
  [[nodiscard]] Result<void> Destroy(std::format_string<Args...> what,
                                     const Args&... args) {
    return Destroy(
        core::LazyFormat(what.get(), std::make_format_args(args...)));
  }

  // The stream, which it must hold.
  [[nodiscard]] cudaStream_t get() const { return stream_.get(); }

 private:
  // Destroys `stream`, and logs a failure.
  static void DestroyLogged(cudaStream_t stream);

  // Takes `stream`, which it destroys.
  explicit Stream(cudaStream_t stream) : stream_(stream) {}

  // The stream, destroyed with its owner.
  core::HandleOwner<cudaStream_t, &Stream::DestroyLogged> stream_;
};

}  // namespace umbra::ext::cuda

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_CUDA_OWNERS_H_
