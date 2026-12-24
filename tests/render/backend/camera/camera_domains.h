// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The input domains of a camera, for the property tests (FUZZ_TEST, see
// tests/main.cc). A domain is the set of values that a property has to hold
// for, and the test draws its inputs from it. These domains give the camera
// models that GenerateRay reads, and the samples that a camera ray takes
// (include/umbra/render/backend/camera/camera_rays.h). They build on the
// domains of the math types (tests/base/math/property_domains.h).
//
// A camera model is drawn whole, number by number. MakeCameraModel does not
// make it from a Camera. So the properties are checked over every model within
// these ranges, whatever camera it could come from:
//
// - either projection;
// - a lens of radius 0 (a pinhole), or of any radius up to 10 cm;
// - any resolution up to 4096 pixels a side;
// - a screen window from 0.001 to 10 units a side, on the axis or off it;
// - any clipping range from a millimeter to a thousand kilometers;
// - motion blur enabled or disabled.
//
// The camera moves over the shutter but does not turn. GenerateRay finds the
// camera's transform between two motion samples by interpolating each of its 16
// numbers. When the two differ only by where the camera stands, every transform
// between them can be undone, as GenerateRay needs. When the camera turns, the
// ones between them are not rotations. Halfway through half a turn, the
// transform even flattens the scene onto a line, and a ray may lose its
// direction. So the domains leave out cameras that turn.

#pragma once

#include <fuzztest/fuzztest.h>

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::camera::testing {

// A camera model, drawn from the ranges of the file's description.
fuzztest::Domain<CameraModel> CameraModels();

// The samples of a camera ray: an offset drawn from the pixel filter, two
// uniforms for the lens and one for the time. A uniform is a number in [0, 1).
// The domain often draws the two ends of that range, 0 and the largest float
// below 1, where rounding does the most harm.
fuzztest::Domain<CameraSamples> CameraSampleSets();

// A column or a row of an image up to 4096 pixels a side, or of the overscan,
// the pixels rendered outside the image, here up to 64 deep.
fuzztest::Domain<std::int32_t> PixelIndices();

}  // namespace umbra::render::backend::camera::testing

UMBRA_ASSUME_NONNULL_END
