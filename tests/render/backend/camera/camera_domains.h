// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The input domains of a camera, for the property tests (FUZZ_TEST, see
// tests/main.cc). They give the camera models that GenerateRay reads, and
// the samples a camera ray takes
// (include/umbra/render/backend/camera/camera_rays.h). They build on the
// domains of the math types (tests/base/math/property_domains.h).
//
// A camera model is drawn whole, as plain data. MakeCameraModel does not
// make it from a Camera. So the properties hold for every model a device
// could be given:
//
// - either projection;
// - a lens of radius 0 (a pinhole), or of any radius up to 10 cm;
// - any resolution up to 4096 pixels a side;
// - any screen window;
// - any clipping range from a millimeter to a thousand kilometers;
// - motion blur enabled or disabled.
//
// The camera moves over the shutter but does not turn. Its motion samples
// are its first transform, translated. GenerateRay interpolates motion
// samples entry by entry. Between two samples that differ by a translation
// alone, the interpolated transform keeps an inverse. A camera that turns
// or mirrors between two samples gives transforms between them that are not
// rotations. Those transforms may flatten space. A scene describes no such
// camera, so the domains leave it out.

#pragma once

#include <fuzztest/fuzztest.h>

#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::camera::testing {

// A camera model, as GenerateRay reads it, drawn from the ranges above.
fuzztest::Domain<CameraModel> CameraModels();

// The samples of a camera ray: an offset drawn from the pixel filter, two
// uniforms for the lens and one for the time. Each uniform includes the
// edges of the uniforms' domain.
fuzztest::Domain<CameraSamples> CameraSampleSets();

// A column or a row of an image up to 4096 pixels a side, or of the
// overscan around it, 64 pixels deep.
fuzztest::Domain<std::int32_t> PixelIndices();

}  // namespace umbra::render::backend::camera::testing

UMBRA_ASSUME_NONNULL_END
