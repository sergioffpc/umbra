// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The functions of Embree that the CPU device calls for every ray, declared
// again as nonblocking. A nonblocking function never makes its thread wait: it
// takes no lock and allocates no memory. Everything on the hot path is
// nonblocking (docs/adr/0003-no-allocations-on-the-hot-path.md).
// include/umbra/base/core/single_source.h explains both ideas.
//
// Why declare them again. clang checks that a nonblocking function calls only
// nonblocking ones. It reads the code of a function to see what it does. But
// these are already compiled, in Embree's library, so clang cannot see inside
// them. This header is where umbra says that it trusts them, each for the
// reason it gives. The RealtimeSanitizer, in a test build, checks that trust as
// the program runs, inside Embree too.
//
// Include this header after Embree's headers, in every file whose hot path
// calls them. See src/device/cpu/trace.h for how a ray is traced.

#pragma once

#include <embree4/rtcore_common.h>
#include <embree4/rtcore_ray.h>
#include <embree4/rtcore_scene.h>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

// NOLINTBEGIN(readability-redundant-declaration): Embree's, with the effect.

// Traces one ray through a committed scene. It reads the BVHs and calls the
// geometries' callbacks on the calling thread. Those callbacks are umbra's
// own, and nonblocking.
extern "C" void rtcIntersect1(RTCScene, struct RTCRayHit*,
                              struct RTCIntersectArguments* UMBRA_NULLABLE)
    [[clang::nonblocking]];

// Traces a packet of 8 rays through a committed scene, those whose lane of
// the mask is not 0. Like rtcIntersect1, it runs on the calling thread and
// calls the geometries' nonblocking callbacks.
extern "C" void rtcIntersect8(const int*, RTCScene, struct RTCRayHit8*,
                              struct RTCIntersectArguments* UMBRA_NULLABLE)
    [[clang::nonblocking]];

// Finds out whether a ray meets anything in a committed scene. Like
// rtcIntersect1, it runs on the calling thread and calls the geometries'
// nonblocking callbacks.
extern "C" void rtcOccluded1(RTCScene, struct RTCRay*,
                             struct RTCOccludedArguments* UMBRA_NULLABLE)
    [[clang::nonblocking]];

// Reads an instance's transform at a given time from a committed scene. It
// only reads the scene.
extern "C" void rtcGetGeometryTransformFromScene(RTCScene, unsigned int, float,
                                                 enum RTCFormat, void*)
    [[clang::nonblocking]];

// NOLINTEND(readability-redundant-declaration)

UMBRA_ASSUME_NONNULL_END
