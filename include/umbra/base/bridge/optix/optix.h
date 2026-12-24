// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OptiX, the library with which umbra's GPUs trace rays. Tracing
// a ray means finding the first surface that it meets. OptiX does on an NVIDIA
// GPU what Embree does on a CPU. src/device/gpu/backend/pipeline.h explains how
// OptiX traces a ray, and what its objects are.
//
// Where OptiX lives. The OptiX that a developer installs holds only headers.
// The code comes with the driver of the GPU, in a file named libnvoptix.so.1.
// The headers declare a table of functions, empty at first. Loading OptiX finds
// the driver's file and fills the table. A machine may have no such file, or
// one that is too old, so loading can fail. This file loads it.
//
// What the bridge adds:
// - errors.h turns OptiX's error codes into messages;
// - owners.h destroys OptiX's objects when their owners go;
// - host.h holds the calls that the CPU makes into OptiX;
// - programs.h holds the calls that umbra's GPU programs make.
//
// Part of the OptiX bridge
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include "umbra/base/bridge/optix/errors.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// Loads the driver's OptiX runtime, once per process. Every later call
// returns what the first call returned. Fails, saying why, when the driver
// has no OptiX runtime, or one too old for the headers umbra is built with.
[[nodiscard]] Result<void> Initialize();

}  // namespace umbra::base::bridge::optix

UMBRA_ASSUME_NONNULL_END
