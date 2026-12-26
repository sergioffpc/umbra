// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The marks of single-source code: code that is written once, and compiled
// both for the CPU and for the GPU. This file owns what single-source code is,
// and what a nonblocking function is.
//
// The problem. umbra renders one image on all the hardware of a machine at
// once. Each part that renders is a device: a group of CPU cores with their
// own memory, or a GPU. Every device renders some of the samples of every
// pixel, and umbra averages them all. So each device has to give the same
// answer to the same question, such as where a ray of light goes next. A CPU
// and a GPU need different machine code. If each had source code of its own,
// the two would slowly drift apart: someone corrects a mistake in one and not
// in the other, or one of them treats a rare case in its own way. The devices
// would then render two different images, and their average would be neither.
//
// The solution. The code that both need is written once, and two compilers
// read it:
//
//                      ┌─ clang ─▶ machine code of the CPU devices
//   one source file ───┤
//                      └─ nvcc ──▶ machine code of the GPU devices
//
// What is single-source. The code is a set of headers, with inline functions
// that work on plain data. It covers what a sample needs: the camera's rays,
// the random numbers, the shapes of the lights, the layout of the image in
// memory, and the mathematics below them (umbra::base::math, and the Imath
// library, which marks its functions in its own way, IMATH_HOSTDEVICE). Finding
// what a ray hits is not single-source. Each kind of device has a library of
// its own for that: Embree on a CPU, OptiX on a GPU.
//
// What single-source code may do. It has to run on a GPU, where much of C++ is
// missing. So it uses:
//
// - no exceptions;
// - no virtual calls;
// - no memory allocation, and no locks;
// - no pointer, except into the device's own memory;
// - no std::span::at(). Its bounds check may throw or abort. The code indexes
//   with iterators instead, and proves that they stay within bounds.
//
// Its types have a fixed size and hold plain data. The CPU writes them, and
// the GPU reads the same bytes.
//
// Two files are there to be compiled by nvcc, so a change that a GPU cannot
// run fails the build: the GPU's path tracer
// (src/device/gpu/backend/wavefront.cu) and
// src/render/backend/integrator/single_source_check.cu.
//
// Nonblocking functions. The hot path is the code that a device repeats for
// every sample of every pixel, so it runs billions of times. A nonblocking
// function is one that never makes its thread wait. Four things would:
//
// - Allocating memory. The allocator is shared by all threads, and may have to
//   ask the operating system for more.
// - Taking a lock. The thread stands still until another one lets go of it.
// - IO, such as reading a file or writing a log. The thread stands still until
//   the disk or the network answers. A file mapped into memory is no better:
//   the first read of a part of it may wait for the disk.
// - On a CPU, writing a variable that other threads write too, even an atomic
//   one. The cores pass the memory that holds it from one to the next, and each
//   waits for its turn. So each thread counts in a variable of its own, and the
//   device adds them up later.
//
// A thread that waits renders nothing. With 64 threads that all reach for one
// lock, 63 of them stand still. So every function of the hot path is
// nonblocking (docs/adr/0003-no-allocations-on-the-hot-path.md,
// docs/adr/0086-nothing-on-the-hot-path-waits.md), and carries a mark that
// says so. Two tools hold it to the mark. clang refuses to compile a marked
// function that calls an unmarked one which may wait. The RealtimeSanitizer, in
// a test build, stops the program if one allocates, takes a lock or does IO as
// it runs. No tool sees the read of a mapped file, or a variable that several
// threads write: whoever reviews the code looks for those.

#pragma once

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

// UMBRA_HOST_DEVICE marks a function that runs on the host and on a GPU.
// Under nvcc it is CUDA's __host__ __device__, which compiles the function
// for both. Under clang it is empty, since a CPU device's code is the
// host's.
//
// UMBRA_NONBLOCKING marks a nonblocking function. It goes after the
// parameters. Under nvcc it is empty, since only clang checks it.
//
// UMBRA_CONSTANT_TABLE marks a table of constants at namespace scope, which
// single-source code reads at positions known only as it runs. The compiler
// computes the table, so no device has to make it or copy it as it starts.
// - Under clang the mark is `inline`: the program has one table.
// - Under nvcc it is `static __device__`: each translation unit has a copy, in
//   the GPU's global memory, where nvcc may read it through the read-only
//   cache. nvcc compiles a module whole, and accepts no inline device variable
//   there.
// A constant that is read only at positions known while compiling needs no
// mark.
// NOLINTBEGIN(cppcoreguidelines-macro-usage): CUDA's execution space
// specifiers are keywords that only nvcc knows.
#ifdef __CUDACC__
#define UMBRA_HOST_DEVICE __host__ __device__
#define UMBRA_NONBLOCKING
#define UMBRA_CONSTANT_TABLE static __device__
#else
#define UMBRA_HOST_DEVICE
#define UMBRA_NONBLOCKING [[clang::nonblocking]]
#define UMBRA_CONSTANT_TABLE inline
#endif
// NOLINTEND(cppcoreguidelines-macro-usage)

UMBRA_ASSUME_NONNULL_END
