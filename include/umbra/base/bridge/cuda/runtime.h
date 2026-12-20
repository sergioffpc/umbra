// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The calls the GPU module makes into the CUDA runtime. They describe the
// GPUs, make one current, choose how a host thread waits for it, wait for a
// stream, and copy between the host and a GPU. Each call fails with the
// runtime's message. A call that succeeds formats no message. Part of the CUDA
// bridge (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <driver_types.h>

#include <cstddef>
#include <format>
#include <span>

#include "umbra/base/bridge/cuda/errors.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::cuda {

// Each call fails with the runtime's message, "CUDA: <what>: <message>
// (<name>)". Each call takes `what` either made, as a core::LazyFormat, or
// as a format string and its arguments. It formats `what` only on failure.

// How many GPUs the runtime sees.
[[nodiscard]] Result<int> DeviceCount(const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<int> DeviceCount(std::format_string<Args...> what,
                                      const Args&... args) {
  return DeviceCount(
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// The properties of the GPU of ordinal `ordinal`. A failure clears the
// runtime's last error, so the calls after it do not report it again.
[[nodiscard]] Result<cudaDeviceProp> DeviceProperties(
    identity::CudaOrdinal ordinal, const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<cudaDeviceProp> DeviceProperties(
    identity::CudaOrdinal ordinal, std::format_string<Args...> what,
    const Args&... args) {
  return DeviceProperties(
      ordinal, core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// The major version of the compute capability of the GPU of ordinal
// `ordinal`.
[[nodiscard]] Result<int> ComputeCapabilityMajor(identity::CudaOrdinal ordinal,
                                                 const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<int> ComputeCapabilityMajor(
    identity::CudaOrdinal ordinal, std::format_string<Args...> what,
    const Args&... args) {
  return ComputeCapabilityMajor(
      ordinal, core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Writes the PCI bus id of the GPU of ordinal `ordinal` into `bus_id`,
// NUL-terminated.
[[nodiscard]] Result<void> PciBusId(identity::CudaOrdinal ordinal,
                                    std::span<char> bus_id,
                                    const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> PciBusId(identity::CudaOrdinal ordinal,
                                    std::span<char> bus_id,
                                    std::format_string<Args...> what,
                                    const Args&... args) {
  return PciBusId(ordinal, bus_id,
                  core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// The version of the CUDA driver, as 1000 × major + 10 × minor.
[[nodiscard]] Result<int> DriverVersion(const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<int> DriverVersion(std::format_string<Args...> what,
                                        const Args&... args) {
  return DriverVersion(
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Makes the GPU of ordinal `ordinal` current on the calling thread.
[[nodiscard]] Result<void> SetDevice(identity::CudaOrdinal ordinal,
                                     const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> SetDevice(identity::CudaOrdinal ordinal,
                                     std::format_string<Args...> what,
                                     const Args&... args) {
  return SetDevice(
      ordinal, core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Has every host thread that waits for the current GPU sleep until the work
// it waits for is done, instead of spinning on a core. A wait wakes some
// microseconds later than a spin would see the work done. It applies to the
// GPU's primary context, which every device made on the GPU shares.
[[nodiscard]] Result<void> SleepWhileWaiting(const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> SleepWhileWaiting(std::format_string<Args...> what,
                                             const Args&... args) {
  return SleepWhileWaiting(
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Waits for the work queued on `stream`.
[[nodiscard]] Result<void> Synchronize(cudaStream_t stream,
                                       const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> Synchronize(cudaStream_t stream,
                                       std::format_string<Args...> what,
                                       const Args&... args) {
  return Synchronize(
      stream, core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// A pitched copy: `rows` rows of `row_bytes` each, from `from` into `to`. A
// pitch is the bytes from the start of one row to the start of the next.
// `kind` says which memory each side is in. cudaMemcpy2DAsync takes each
// size as a size_t of bytes. A pitched copy moves a
// rectangle out of a larger one. Examples are a plane of a film, row by
// row, or one field out of an array of records.
struct Copy2D {
  // The first byte written, and the bytes from one written row to the next.
  void* UMBRA_NULLABLE to = nullptr;
  quantity::Bytes to_pitch{0};
  // The first byte read, and the bytes from one read row to the next.
  const void* UMBRA_NULLABLE from = nullptr;
  quantity::Bytes from_pitch{0};
  // The bytes of each row, at most either pitch, and the number of rows.
  quantity::Bytes row_bytes{0};
  std::size_t rows = 0;
  // Host to GPU, GPU to host, or GPU to GPU.
  cudaMemcpyKind kind = cudaMemcpyDefault;
};

// Queues `copy` on `stream`. Host memory that the copy reads or writes must
// live until the stream has run it.
[[nodiscard]] Result<void> Copy2DAsync(const Copy2D& copy, cudaStream_t stream,
                                       const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> Copy2DAsync(const Copy2D& copy, cudaStream_t stream,
                                       std::format_string<Args...> what,
                                       const Args&... args) {
  return Copy2DAsync(
      copy, stream,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

}  // namespace umbra::base::bridge::cuda

UMBRA_ASSUME_NONNULL_END
