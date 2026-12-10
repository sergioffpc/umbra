// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The input domains of a camera, for the property tests (FUZZ_TEST, see
// tests/main.cc): the camera models GenerateRay reads and the samples a
// camera ray takes (include/umbra/device/camera_rays.h), built from the
// domains of the math types (tests/math/property_domains.h).
//
// A camera model is drawn whole, as plain data, rather than made from a
// Camera by MakeCameraModel, so that the properties hold for every model a
// device could be given: either projection, a lens of radius 0 (a pinhole)
// or of any radius up to 10 cm, any resolution up to 4096 pixels a side,
// any screen window, any clipping range from a millimeter to a thousand
// kilometers, with or without motion blur.
//
// The camera moves over the shutter but does not turn: its motion samples
// are its first transform, translated. Camera motion samples are
// interpolated entry by entry, which keeps a transform affine only while
// it translates; a camera that turns or mirrors between two samples gives
// matrices between them that are not rotations, and may flatten space.
// Such a camera is not one a scene describes, and is left out.

#pragma once

#include <fuzztest/fuzztest.h>

#include <cstdint>

#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::testing {

// A camera model, as GenerateRay reads it.
fuzztest::Domain<CameraModel> CameraModels();

// The samples of a camera ray: an offset drawn from the pixel filter, two
// uniforms for the lens and one for the time, each with the edges of the
// uniforms' domain.
fuzztest::Domain<CameraSamples> CameraSampleSets();

// A column or a row of an image up to 4096 pixels a side, and of the
// overscan around it, 64 pixels deep.
fuzztest::Domain<std::int32_t> PixelIndices();

}  // namespace umbra::device::testing

UMBRA_ASSUME_NONNULL_END
