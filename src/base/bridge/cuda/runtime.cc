// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the CUDA bridge calls the runtime.
//
// 1. Each call hands the runtime its arguments. Check turns the runtime's
//    error code into a message.
// 2. A failure to describe a GPU also clears the runtime's last error. So
//    the calls after it do not report the error again.

#include "umbra/base/bridge/cuda/runtime.h"

#include <cuda_runtime_api.h>
#include <driver_types.h>

#include <expected>
#include <span>
#include <utility>

#include "umbra/base/bridge/cuda/errors.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/identity/identity.h"

namespace umbra::base::bridge::cuda {

Result<int> DeviceCount(const core::LazyFormat& what) {
  int count = 0;
  return Check(cudaGetDeviceCount(&count), what).transform([&] {
    return count;
  });
}

Result<cudaDeviceProp> DeviceProperties(identity::CudaOrdinal ordinal,
                                        const core::LazyFormat& what) {
  cudaDeviceProp properties{};
  if (auto read = Check(
          cudaGetDeviceProperties(&properties, std::to_underlying(ordinal)),
          what);
      !read.has_value()) {
    static_cast<void>(cudaGetLastError());
    return std::unexpected(read.error());
  }
  return properties;
}

Result<int> ComputeCapabilityMajor(identity::CudaOrdinal ordinal,
                                   const core::LazyFormat& what) {
  int major = 0;
  return Check(cudaDeviceGetAttribute(&major, cudaDevAttrComputeCapabilityMajor,
                                      std::to_underlying(ordinal)),
               what)
      .transform([&] { return major; });
}

Result<void> PciBusId(identity::CudaOrdinal ordinal, std::span<char> bus_id,
                      const core::LazyFormat& what) {
  return Check(
      cudaDeviceGetPCIBusId(bus_id.data(), static_cast<int>(bus_id.size()),
                            std::to_underlying(ordinal)),
      what);
}

Result<int> DriverVersion(const core::LazyFormat& what) {
  int version = 0;
  return Check(cudaDriverGetVersion(&version), what).transform([&] {
    return version;
  });
}

Result<void> SetDevice(identity::CudaOrdinal ordinal,
                       const core::LazyFormat& what) {
  return Check(cudaSetDevice(std::to_underlying(ordinal)), what);
}

Result<void> SleepWhileWaiting(const core::LazyFormat& what) {
  return Check(cudaSetDeviceFlags(cudaDeviceScheduleBlockingSync), what);
}

Result<void> Synchronize(cudaStream_t stream, const core::LazyFormat& what) {
  return Check(cudaStreamSynchronize(stream), what);
}

Result<void> Copy2DAsync(const Copy2D& copy, cudaStream_t stream,
                         const core::LazyFormat& what) {
  return Check(
      cudaMemcpy2DAsync(copy.to, copy.to_pitch.Value(), copy.from,
                        copy.from_pitch.Value(), copy.row_bytes.Value(),
                        copy.rows, copy.kind, stream),
      what);
}

}  // namespace umbra::base::bridge::cuda
