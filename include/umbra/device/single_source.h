// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What single-source code is marked with: functions written once, compiled
// by clang for the CPU devices and by nvcc for the GPU devices.
//
// A CPU device and a GPU device must render the same image from the same
// render data, sample for sample: the same camera rays, the same pixel
// filter, the same sampler, the same light shapes and the same film
// layout. Written twice, two copies of an algorithm drift apart in
// rounding and in edge cases, and the two devices' sample passes of one
// image would not agree. So the code of the hot path that does not depend on a
// device's ray-tracing library is written once, in headers, as inline
// functions on plain data: CameraModel, LightShape, FilmLayout and Imath's
// types, whose functions Imath itself marks IMATH_HOSTDEVICE. clang
// compiles them into the CPU devices, and nvcc into the GPU devices'
// kernels, where src/device/single_source_check.cu keeps them compiling.
//
// Single-source code holds to what a GPU kernel can run: no exceptions, no
// virtual calls, no allocations
// (docs/adr/0003-no-allocations-on-the-hot-path.md), no locks, no pointer
// but into the device's own memory, and no std::span::at(), whose bounds
// check may throw or abort, so it indexes with iterators whose bounds it
// proves. Its types are plain data of a fixed size, so that a GPU reads
// them as the host wrote them, byte for byte.

#ifndef UMBRA_DEVICE_SINGLE_SOURCE_H_
#define UMBRA_DEVICE_SINGLE_SOURCE_H_

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

// UMBRA_HOST_DEVICE marks a function that runs on the host and on a GPU:
// under nvcc, CUDA's __host__ __device__, which compiles it for both; under
// clang, nothing, since a CPU device's code is the host's.
//
// UMBRA_NONBLOCKING declares, after its parameters, a function of the hot
// path that neither allocates nor locks
// (docs/adr/0003-no-allocations-on-the-hot-path.md): every thread of a
// device renders pixels at once, and one that waits on the allocator or on
// a lock stalls its pixels while it holds up the others. clang and the
// RealtimeSanitizer hold it to that; under nvcc it is empty.
// NOLINTBEGIN(cppcoreguidelines-macro-usage): CUDA's execution space
// specifiers are keywords that only nvcc knows.
#ifdef __CUDACC__
#define UMBRA_HOST_DEVICE __host__ __device__
#define UMBRA_NONBLOCKING
#else
#define UMBRA_HOST_DEVICE
#define UMBRA_NONBLOCKING [[clang::nonblocking]]
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_SINGLE_SOURCE_H_
