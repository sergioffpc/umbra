// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Owners of what the CUDA runtime hands out: memory on a GPU, and streams.
// include/umbra/base/bridge/cuda/runtime.h says what a stream is. An owner
// frees what it holds when it goes (include/umbra/base/core/handle_owner.h). So
// a failure halfway through a commit leaks nothing on the GPU.
//
// Why the bytes are counted. A GPU has a fixed amount of memory, and people
// want to know what fills it. A device reports the bytes that it holds, and the
// bytes that it copied to the GPU
// (include/umbra/contract/metric/commit_figures.h). Going through all the
// buffers each time would be slow. So every buffer adds its bytes to a count
// for its GPU as it is allocated, and takes them off as it is freed. A copy
// from the CPU's memory adds to a second count.
//
// Accounts. The device also reports what the bytes are for, such as geometry or
// light. So the count of each GPU is split into accounts, and each buffer names
// its account as it is allocated. What each account means is the caller's to
// say.
//
// The bridge takes and returns its sizes as quantity::Bytes. It hands the CUDA
// runtime a size_t of bytes, which is what cudaMalloc and cudaMemcpy take
// (docs/adr/0069-quantities-carry-their-unit.md, rule 2). Part of the CUDA
// bridge (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <cuda.h>
#include <driver_types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <utility>

#include "umbra/base/bridge/cuda/errors.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::cuda {

// The tag of the accounts a GPU's held bytes are split into.
struct BufferAccountTag {
  using Rep = std::uint8_t;
};

// An account of a GPU's held bytes: one of kBufferAccounts, which the caller
// of Allocate and Upload names.
using BufferAccount = quantity::Index<BufferAccountTag>;

// The number of accounts per GPU. A buffer of an account beyond them counts
// in the last.
inline constexpr std::size_t kBufferAccounts = 16;

// What the DeviceBuffers of one GPU have counted since the process started.
struct BufferCounts {
  // The bytes the buffers hold now: those allocated, less those freed. It
  // is the sum of held_by_account.
  quantity::Bytes held_bytes{0};
  // held_bytes by account, by the account's position.
  std::array<quantity::Bytes, kBufferAccounts> held_by_account{};
  // The bytes written into the buffers from the host, by Write and Upload.
  quantity::Bytes uploaded_bytes{0};
};

// The number of GPUs whose buffers are counted: those of CUDA ordinals 0 to
// kMaxCountedGpus − 1. A buffer on a GPU of a higher ordinal is not counted.
inline constexpr int kMaxCountedGpus = 64;

// What the buffers on the GPU of CUDA ordinal `ordinal` counted. Zeros for
// an ordinal that is not counted. Any thread may call it.
[[nodiscard]] BufferCounts CountsOf(identity::CudaOrdinal ordinal);

// Bytes in the memory of the current GPU, freed with the buffer. The GPU
// the buffer was allocated on must be current when the buffer is freed. An
// empty buffer holds no bytes. A free that fails is logged as a warning.
// While the buffer holds its bytes, they count in its GPU's held bytes
// (CountsOf), under its account. The bytes written into it from the host
// count too.
class UMBRA_OWNER DeviceBuffer {
 public:
  DeviceBuffer() = default;

  // Allocates a buffer of `size` on the current GPU, uninitialized, or
  // none for a size of 0. Its bytes count under `account`. Fails when the
  // GPU has not that much memory free.
  [[nodiscard]] static Result<DeviceBuffer> Allocate(quantity::Bytes size,
                                                     BufferAccount account);

  // A copy of `bytes`, uploaded on `stream`, whose bytes count under
  // `account`. The copy is queued, so `bytes` must live until the stream has
  // run it.
  [[nodiscard]] static Result<DeviceBuffer> Upload(
      std::span<const std::byte> bytes, BufferAccount account,
      cudaStream_t stream);

  // A copy of `values`, uploaded on `stream` as Upload does.
  template <typename T>
  [[nodiscard]] static Result<DeviceBuffer> UploadOf(std::span<const T> values,
                                                     BufferAccount account,
                                                     cudaStream_t stream) {
    return Upload(std::as_bytes(values), account, stream);
  }

  // Uploads `bytes` on `stream` into the buffer, `offset` from its start.
  // Fails and writes nothing when the bytes would overrun the buffer. The
  // copy is queued, as Upload's is.
  // NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
  [[nodiscard]] Result<void> Write(std::span<const std::byte> bytes,
                                   quantity::Bytes offset, cudaStream_t stream);

  // Downloads `bytes.size()` bytes on `stream` from the buffer, `offset`
  // from its start, into `bytes`. Fails and reads nothing when the bytes
  // would overrun the buffer. The copy is queued, so `bytes` must live until
  // the stream has run it.
  [[nodiscard]] Result<void> Read(std::span<std::byte> bytes,
                                  quantity::Bytes offset,
                                  cudaStream_t stream) const;

  // Sets every byte of the buffer to 0 on `stream`. The write is queued.
  // NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
  [[nodiscard]] Result<void> Zero(cudaStream_t stream);

  // Copies `source` on `stream` into the buffer, `offset` from its start,
  // from GPU memory to GPU memory. Fails and copies nothing when `source`
  // would overrun the buffer.
  // NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
  [[nodiscard]] Result<void> CopyFrom(const DeviceBuffer& source,
                                      quantity::Bytes offset,
                                      cudaStream_t stream);

  // The buffer's address on the GPU; 0 when it is empty.
  [[nodiscard]] CUdeviceptr address() const { return memory_.get().address; }
  // The address `offset` from the buffer's start. CUDA counts an address in
  // bytes.
  [[nodiscard]] CUdeviceptr AddressAt(quantity::Bytes offset) const {
    return address() + offset.Value();
  }
  // The buffer's size; 0 when it is empty.
  [[nodiscard]] quantity::Bytes size() const { return memory_.get().size; }

 private:
  // The memory a buffer holds; none when its address is 0.
  struct Memory {
    // The memory's address on the GPU.
    CUdeviceptr address = 0;
    // The memory's size.
    quantity::Bytes size{0};
    // The CUDA ordinal of the GPU the memory lies on. That GPU's counts
    // include the memory.
    identity::CudaOrdinal ordinal{};
    // The account of the GPU's counts the memory counts under.
    BufferAccount account;

    bool operator==(const Memory&) const = default;
  };

  // Frees `memory`, takes its bytes off its GPU's held bytes, and logs a
  // failure.
  static void Free(Memory memory);

  // Takes ownership of `memory`, which the buffer frees.
  explicit DeviceBuffer(Memory memory) : memory_(memory) {}

  // The memory, freed with the buffer.
  core::HandleOwner<Memory, &DeviceBuffer::Free> memory_;
};

// Uploads `values` on `stream` into new memory of `account`, which replaces
// what `buffer` holds. When the upload fails, `buffer` keeps what it held.
template <typename T>
[[nodiscard]] Result<void> Replace(DeviceBuffer& buffer,
                                   std::span<const T> values,
                                   BufferAccount account, cudaStream_t stream) {
  return DeviceBuffer::UploadOf(values, account, stream)
      .transform([&](DeviceBuffer uploaded) { buffer = std::move(uploaded); });
}

// A stream of the current GPU that does not wait for the default stream.
// The stream is destroyed with its owner, or by Destroy. A destroy that
// fails in the destructor is logged as a warning.
class UMBRA_OWNER Stream {
 public:
  Stream() = default;

  // Creates a stream on the current GPU. Only a failure formats `what`.
  [[nodiscard]] static Result<Stream> Create(const core::LazyFormat& what);

  // As above, and formats `what` with `args` only when it fails.
  template <typename... Args>
  [[nodiscard]] static Result<Stream> Create(std::format_string<Args...> what,
                                             const Args&... args) {
    return Create(core::LazyFormat(what.get(), std::make_format_args(args...)));
  }

  // Destroys the stream now, if the owner holds one, and fails as the
  // runtime does. Only a failure formats `what`.
  [[nodiscard]] Result<void> Destroy(const core::LazyFormat& what);

  // As above, and formats `what` with `args` only when it fails.
  template <typename... Args>
  [[nodiscard]] Result<void> Destroy(std::format_string<Args...> what,
                                     const Args&... args) {
    return Destroy(
        core::LazyFormat(what.get(), std::make_format_args(args...)));
  }

  // The stream, which the owner must hold.
  [[nodiscard]] cudaStream_t get() const { return stream_.get(); }

 private:
  // Destroys `stream`, and logs a failure.
  static void DestroyLogged(cudaStream_t stream);

  // Takes ownership of `stream`, which the owner destroys.
  explicit Stream(cudaStream_t stream) : stream_(stream) {}

  // The stream, destroyed with its owner.
  core::HandleOwner<cudaStream_t, &Stream::DestroyLogged> stream_;
};

}  // namespace umbra::base::bridge::cuda

UMBRA_ASSUME_NONNULL_END
