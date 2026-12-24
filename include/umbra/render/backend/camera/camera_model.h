// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the host makes the camera model of a render product. A scene describes a
// camera as a photographer does, by its focal length, its film and its
// f-number. The rays need two other things: the screen window that the camera
// looks through, and the radius of its lens. MakeCameraModel works them out,
// once per product, before a device renders it. So no ray does this work again.
// include/umbra/render/backend/camera/camera_rays.h explains the window, the
// lens and the rays.
//
// The film's size. USD calls it the aperture. In photography that word names
// the opening of the lens, and here it never does. A common film measures
// 36 × 24 mm.
//
// The focal length. The focal length F says how far the film lies behind the
// center of the lens. It decides how much of the scene the camera sees. The
// lines that cross the edges of the film, at a distance F, cross the edges of
// the screen window, at a distance of 1. So the window is the film divided by
// F. For F = 50 mm, the 36 × 24 mm film gives a window of 0.72 × 0.48. From
// above:
//
//                         ╱┃
//                     ╱    ┃
//                 ╱        ┃
//     lens    ● θ          ┃  the window, 0.72 wide
//                 ╲        ┃
//                     ╲    ┃
//                         ╲┃
//             ├────────────┤
//                   1
//
// The angle θ is the horizontal field of view. Half the window's width is the
// tangent of half of θ. Here tan(θ/2) = 0.36, so θ is about 39.6°. At
// F = 100 mm the window is half as wide, and θ is about 20.4°. The camera sees
// less of the scene, and each thing fills more of the image.
//
// Two adjustments. The film may have another shape than the image. So it is
// first made to match, which is called conforming
// (include/umbra/contract/product/image.h). The film may also lie off the
// lens's axis, by the aperture offset. That shifts the window without turning
// the camera. For a film a_w wide, conformed, and an offset o_x to the right,
// the window runs from
//
//   (o_x − a_w/2) / F   to   (o_x + a_w/2) / F
//
// and likewise in height. For example, an offset of 5 mm moves the window of
// 0.72 by 0.1, so it runs from −0.26 to 0.46.
//
// An orthographic camera does not divide by F. Its window is the film itself,
// in meters.
//
// The f-number. The f-number N says how wide the lens opens. The opening is
// F / N across, so a larger N is a smaller opening. The radius of the lens is
// half of that:
//
//   r = F / (2N)
//
// For F = 50 mm and N = 2, the opening is 25 mm across, and r = 12.5 mm.
//
// When the lens is a pinhole. The radius is 0, and everything is sharp, in any
// of these cases:
//
// - the product does not render depth of field;
// - the camera is orthographic;
// - the f-number or the focus distance is 0.
//
// What the model leaves out. A real lens moves away from the film to focus on
// near things. Focused at d, a thin lens sits F·d / (d − F) from the film,
// 51.3 mm for F = 50 mm and d = 2 m. So it sees slightly less of the scene. In
// umbra the window stays the same at every focus distance.
//
// This file stands apart from camera_rays.h, which is single-source
// (include/umbra/base/core/single_source.h). This file reads the frame
// parameters (include/umbra/contract/product/frame_parameters.h), which are
// host code only.

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/camera.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::camera {

// The camera model of `camera` for the product that `frame` renders. The model
// keeps the first kMaxCameraSamples motion samples, and drops any others.
[[nodiscard]] CameraModel MakeCameraModel(
    const contract::prim::Camera& camera,
    const contract::product::FrameParameters& frame);

}  // namespace umbra::render::backend::camera

UMBRA_ASSUME_NONNULL_END
