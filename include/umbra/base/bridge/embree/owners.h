// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Owners of Embree's scenes and geometries, and access to the process's Embree
// device, which Initialize creates and embree.cc owns.
//
// An owner releases what it holds when it goes
// (include/umbra/base/core/handle_owner.h). Embree counts how many references
// there are to each of its objects, and frees an object when the last one goes.
// An owner releases only its own reference. A geometry thus outlives its owner
// for as long as a scene still uses it. See src/device/cpu/trace.h for the
// scenes the CPU device builds.

#pragma once

#include <embree4/rtcore_device.h>
#include <embree4/rtcore_geometry.h>
#include <embree4/rtcore_scene.h>

#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::embree {

// The Embree device that Initialize created, or null before Initialize. The
// Embree device lives until the process exits. Every scene is made with it.
[[nodiscard]] RTCDevice UMBRA_NULLABLE ProcessDevice();

// An Embree scene, released when its owner is destroyed. Once committed, the
// scene is a BVH: a BLAS or a TLAS.
using Scene = core::HandleOwner<RTCScene, rtcReleaseScene>;

// An Embree geometry, released when its owner is destroyed. A scene the
// geometry is attached to holds a reference of its own.
using Geometry = core::HandleOwner<RTCGeometry, rtcReleaseGeometry>;

}  // namespace umbra::base::bridge::embree

UMBRA_ASSUME_NONNULL_END
