// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to CUDA, NVIDIA's interface to its GPUs. This file holds the calls
// that the GPU module makes into the CUDA runtime, the library through which
// the CPU gives work to a GPU.
//
// What a GPU is to a program. A GPU has its own cores and its own memory. A
// program runs on the CPU, the host. It cannot read the GPU's memory directly,
// and the GPU does not run the program's code by itself. The program copies
// data to the GPU, asks it to run something, and copies the result back.
//
// Streams. A stream is a queue of such requests, which the GPU takes one after
// another. The host does not wait: it adds a request and goes on. When it needs
// the result, it waits for the stream to finish:
//
//   host     add copy, add launch, add copy   other work    wait ─┐
//   stream      └─▶ copy to GPU ──▶ launch ──▶ copy back ─────────┴▶ done
//
// What the bridge adds. A CUDA call returns a code when it fails. Each function
// here returns a message that says what umbra tried and what the runtime
// answered. Some of the calls are on the hot path, where nothing may allocate
// memory. So a call that succeeds formats no message
// (include/umbra/base/core/lazy_format.h). Part of the CUDA bridge
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// The other parts of the bridge are beside this file:
// - owners.h owns GPU memory and streams;
// - errors.h turns the runtime's codes into messages;
// - conversions.h converts an address from CUDA's driver to its runtime.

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

// The major version of the compute capability of the GPU of ordinal `ordinal`.
// The compute capability is NVIDIA's number for a generation of GPUs and what
// they can do.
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

// Has every host thread that waits for the current GPU sleep until the work it
// waits for is done. Otherwise the thread would spin: it would ask again and
// again, and keep a CPU core busy. A thread that sleeps notices the end some
// microseconds later than one that spins. The setting belongs to the GPU's
// primary context, the state that the process keeps for that GPU. Every device
// made on the GPU shares it.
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

// A pitched copy moves a rectangle out of a larger one, row by row. It copies
// `rows` rows of `row_bytes` each, from `from` into `to`. A pitch is the bytes
// from the start of one row to the start of the next. The bytes between the end
// of a row and the next start are skipped:
//
//   from ─▶ ████████░░░░░░░░
//           ████████░░░░░░░░
//           ████████░░░░░░░░
//           └──────┘ row_bytes
//           └──────────────┘ from_pitch
//
// For example, it copies a plane of a film, or one field out of an array of
// records. `kind` says which memory each side is in. cudaMemcpy2DAsync takes
// each size as a size_t of bytes.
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
