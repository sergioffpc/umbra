// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the CUDA bridge allocates, fills and frees memory on a GPU, and creates
// and destroys streams.
//
// 1. An allocation of 0 bytes makes an empty buffer, without a call to the
//    runtime.
// 2. A write or a copy first checks that it fits the buffer. Then it queues the
//    copy on the stream, and returns before the copy runs.
// 3. A destructor has nobody to return a failure to, so it logs a warning. If
//    making the text of the warning throws, it logs the exception's message
//    instead.
// 4. The buffers count their bytes per GPU:
//    a. An allocation records the current GPU's ordinal in the buffer. It adds
//       its bytes to that GPU's held bytes.
//    b. A free takes the bytes off, whether or not the runtime frees them.
//    c. A write from the host adds its bytes to the GPU's uploaded bytes.
//    d. The counts are relaxed atomics. Several threads may add to one at once,
//       and none is lost. They say nothing about the order of other work.

#include "umbra/base/bridge/cuda/owners.h"

#include <cuda.h>
#include <cuda_runtime_api.h>
#include <driver_types.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <span>
#include <utility>

#include "log.h"
#include "umbra/base/bridge/cuda/conversions.h"
#include "umbra/base/bridge/cuda/errors.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/log_hook.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::bridge::cuda {
namespace {

// Fails when a copy of `copied` at `offset` does not fit in `size`. The
// test is written so that no sum can overflow.
Result<void> CheckFits(quantity::Bytes copied, quantity::Bytes offset,
                       quantity::Bytes size) {
  if (offset > size || copied > size - offset) {
    return std::unexpected(
        std::format("a copy of {} bytes at {} overruns a buffer of {}",
                    copied.Value(), offset.Value(), size.Value()));
  }
  return {};
}

// The size of `bytes`.
quantity::Bytes SizeOf(std::span<const std::byte> bytes) {
  return quantity::Bytes(bytes.size());
}

// The counts of one GPU's buffers, as atomics. Threads of several devices
// may then count at the same time.
struct AtomicCounts {
  // See BufferCounts::held_by_account. Their sum is BufferCounts::held_bytes.
  std::array<std::atomic<std::uint64_t>, kBufferAccounts> held_by_account{};
  // See BufferCounts::uploaded_bytes.
  std::atomic<std::uint64_t> uploaded_bytes{0};
};

// The counts of the GPU of CUDA ordinal `ordinal`, or null for an ordinal
// that is not counted.
AtomicCounts* UMBRA_NULLABLE CountsAt(identity::CudaOrdinal ordinal) {
  static std::array<AtomicCounts, kMaxCountedGpus> counts;
  // The ordinal's number is the GPU's position among the counts.
  const std::int32_t number = std::to_underlying(ordinal);
  if (number < 0 || number >= kMaxCountedGpus) {
    return nullptr;
  }
  // The check above keeps `number` in range. The hardened span aborts
  // otherwise.
  return &std::span(counts)
              .subspan(static_cast<std::size_t>(number), 1)
              .front();
}

// The held bytes of `account` among `counts`. An account beyond the last
// counts in the last.
std::atomic<std::uint64_t>& HeldOf(AtomicCounts& counts,
                                   BufferAccount account) {
  const std::size_t position =
      std::min(account.Position(), kBufferAccounts - 1);
  // The min above keeps `position` in range. The hardened span aborts
  // otherwise.
  return std::span(counts.held_by_account).subspan(position, 1).front();
}

}  // namespace

BufferCounts CountsOf(identity::CudaOrdinal ordinal) {
  const AtomicCounts* UMBRA_NULLABLE const counts = CountsAt(ordinal);
  if (counts == nullptr) {
    return {};
  }
  BufferCounts read{
      .held_bytes = {},
      .held_by_account = {},
      .uploaded_bytes = quantity::Bytes(
          counts->uploaded_bytes.load(std::memory_order_relaxed)),
  };
  for (std::size_t account = 0; account < kBufferAccounts; ++account) {
    const quantity::Bytes held(
        counts->held_by_account.at(account).load(std::memory_order_relaxed));
    read.held_by_account.at(account) = held;
    read.held_bytes += held;
  }
  return read;
}

void DeviceBuffer::Free(Memory memory) {
  if (AtomicCounts* UMBRA_NULLABLE const counts = CountsAt(memory.ordinal);
      counts != nullptr) {
    HeldOf(*counts, memory.account)
        .fetch_sub(memory.size.Value(), std::memory_order_relaxed);
  }
  if (cudaFree(PointerOf(memory.address)) != cudaSuccess) {
    try {
      Logging().Log(
          diagnostic::LogLevel::kWarning,
          std::format("CUDA: cannot free {} bytes: {}", memory.size.Value(),
                      cudaGetErrorString(cudaGetLastError())));
    } catch (const std::exception& error) {
      Logging().Log(diagnostic::LogLevel::kWarning, error.what());
    }
  }
}

Result<DeviceBuffer> DeviceBuffer::Allocate(quantity::Bytes size,
                                            BufferAccount account) {
  if (size == quantity::Bytes()) {
    return DeviceBuffer();
  }
  // cudaMalloc takes the size as a size_t of bytes.
  const std::size_t bytes = size.Value();
  // The CUDA runtime gives the current GPU's ordinal as an int.
  int current = 0;
  void* pointer = nullptr;
  if (auto allocated =
          Check(cudaGetDevice(&current), "cannot read the current device")
              .and_then([&] {
                return Check(cudaMalloc(&pointer, bytes),
                             "cannot allocate {} bytes", bytes);
              });
      !allocated.has_value()) {
    return std::unexpected(allocated.error());
  }
  const identity::CudaOrdinal ordinal{current};
  if (AtomicCounts* UMBRA_NULLABLE const counts = CountsAt(ordinal);
      counts != nullptr) {
    HeldOf(*counts, account).fetch_add(bytes, std::memory_order_relaxed);
  }
  return DeviceBuffer(Memory{
      .address = std::bit_cast<CUdeviceptr>(pointer),
      .size = size,
      .ordinal = ordinal,
      .account = account,
  });
}

Result<DeviceBuffer> DeviceBuffer::Upload(std::span<const std::byte> bytes,
                                          BufferAccount account,
                                          cudaStream_t stream) {
  auto buffer = Allocate(SizeOf(bytes), account);
  if (!buffer.has_value()) {
    return buffer;
  }
  if (auto written = buffer->Write(bytes, quantity::Bytes(), stream);
      !written.has_value()) {
    return std::unexpected(written.error());
  }
  return buffer;
}

// NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
Result<void> DeviceBuffer::Write(std::span<const std::byte> bytes,
                                 quantity::Bytes offset, cudaStream_t stream) {
  if (bytes.empty()) {
    return {};
  }
  if (auto fits = CheckFits(SizeOf(bytes), offset, size()); !fits.has_value()) {
    return fits;
  }
  if (AtomicCounts* UMBRA_NULLABLE const counts =
          CountsAt(memory_.get().ordinal);
      counts != nullptr) {
    counts->uploaded_bytes.fetch_add(bytes.size(), std::memory_order_relaxed);
  }
  return Check(
      cudaMemcpyAsync(PointerOf(address() + offset.Value()), bytes.data(),
                      bytes.size(), cudaMemcpyHostToDevice, stream),
      "cannot upload {} bytes", bytes.size());
}

Result<void> DeviceBuffer::Read(std::span<std::byte> bytes,
                                quantity::Bytes offset,
                                cudaStream_t stream) const {
  if (bytes.empty()) {
    return {};
  }
  if (auto fits = CheckFits(quantity::Bytes(bytes.size()), offset, size());
      !fits.has_value()) {
    return fits;
  }
  return Check(
      cudaMemcpyAsync(bytes.data(), PointerOf(address() + offset.Value()),
                      bytes.size(), cudaMemcpyDeviceToHost, stream),
      "cannot download {} bytes", bytes.size());
}

// NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
Result<void> DeviceBuffer::Zero(cudaStream_t stream) {
  if (size() == quantity::Bytes()) {
    return {};
  }
  // cudaMemsetAsync takes the size as a size_t of bytes.
  return Check(cudaMemsetAsync(PointerOf(address()), 0, size().Value(), stream),
               "cannot zero {} bytes", size().Value());
}

// NOLINTNEXTLINE(readability-make-member-function-const): writes its memory.
Result<void> DeviceBuffer::CopyFrom(const DeviceBuffer& source,
                                    quantity::Bytes offset,
                                    cudaStream_t stream) {
  if (source.size() == quantity::Bytes()) {
    return {};
  }
  if (auto fits = CheckFits(source.size(), offset, size()); !fits.has_value()) {
    return fits;
  }
  // cudaMemcpyAsync takes the size as a size_t of bytes.
  const std::size_t bytes = source.size().Value();
  return Check(cudaMemcpyAsync(PointerOf(address() + offset.Value()),
                               PointerOf(source.address()), bytes,
                               cudaMemcpyDeviceToDevice, stream),
               "cannot copy {} bytes", bytes);
}

void Stream::DestroyLogged(cudaStream_t stream) {
  try {
    if (auto destroyed =
            Check(cudaStreamDestroy(stream), "cannot destroy a stream");
        !destroyed.has_value()) {
      Logging().Log(diagnostic::LogLevel::kWarning, destroyed.error());
    }
  } catch (const std::exception& error) {
    Logging().Log(diagnostic::LogLevel::kWarning, error.what());
  }
}

Result<Stream> Stream::Create(const core::LazyFormat& what) {
  cudaStream_t stream = nullptr;
  return Check(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking), what)
      .transform([&] { return Stream(stream); });
}

Result<void> Stream::Destroy(const core::LazyFormat& what) {
  if (stream_.get() == nullptr) {
    return {};
  }
  return Check(cudaStreamDestroy(stream_.release()), what);
}

}  // namespace umbra::base::bridge::cuda
