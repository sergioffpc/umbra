// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The marks of single-source code. Single-source code is written once.
// clang compiles it for the CPU devices, and nvcc for the GPU devices.
//
// A CPU device and a GPU device must render the same image from the same
// render data, sample for sample. They need the same camera rays, pixel
// filter, sampler, light shapes and film layout. Two copies of an
// algorithm drift apart in rounding and in edge cases. The two devices'
// sample passes of one image would then not agree.
//
// So the hot path's code is written once, except what depends on a
// device's ray-tracing library. It lives in headers, as inline functions on
// plain data. Examples are CameraModel, LightShape, FilmLayout, and the
// types of umbra::base::math and Imath. Imath marks its own functions
// IMATH_HOSTDEVICE. clang compiles this code into the CPU devices. nvcc
// compiles it into the GPU devices' kernels.
// src/render/backend/integrator/single_source_check.cu keeps it compiling under
// nvcc.
//
// Single-source code holds to what a GPU kernel can run:
//
// - no exceptions;
// - no virtual calls;
// - no allocations (docs/adr/0003-no-allocations-on-the-hot-path.md);
// - no locks;
// - no pointer but into the device's own memory;
// - no std::span::at(), whose bounds check may throw or abort. The code
//   indexes with iterators whose bounds it proves instead.
//
// Its types are plain data of a fixed size. A GPU then reads them as the
// host wrote them, byte for byte.

#pragma once

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

// UMBRA_HOST_DEVICE marks a function that runs on the host and on a GPU.
// Under nvcc it is CUDA's __host__ __device__, which compiles the function
// for both. Under clang it is empty, since a CPU device's code is the
// host's.
//
// UMBRA_NONBLOCKING marks a function of the hot path that neither allocates
// nor locks (docs/adr/0003-no-allocations-on-the-hot-path.md). It goes
// after the parameters. Every thread of a device renders pixels at once. A
// thread that waits on the allocator or on a lock stalls its own pixels.
// It also holds up the other threads. clang and the RealtimeSanitizer hold
// the function to the mark. Under nvcc the mark is empty.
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
