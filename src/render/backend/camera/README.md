# camera

The camera's part of a render: which part of the scene each pixel sees. For
each sample of a pixel, the module gives a ray, a straight line from the camera
out into the scene. The first thing that the ray meets is what the pixel sees.

The module covers three cameras:

- the pinhole, which sees everything sharp;
- the thin lens, which is sharp at one distance and blurs the others;
- the orthographic camera, whose rays run side by side, so that far things look
  no smaller than near ones.

A ray is made in three steps. The pixel gives a point of the screen window, the
rectangle that the camera looks through. That point gives a ray in camera space,
where the camera sits at the origin. The camera's transform then carries the ray
into world space, where the scene is.

The module depends on `prim`, for the camera that the render data describe.
It depends on `product`, for the image and the frame parameters. It also
depends on `math`, `quantity` and `core`. It includes nothing of the group
`device`. The device backends `cpu` and `gpu` depend on it, and so do
`integrator`, `memory` and `commit`
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

The camera model and the rays are single-source: the same source file is
compiled twice. clang compiles it into the CPU devices, and nvcc into the GPU
devices' kernels. The GPU module builds `camera_rays.cc` in.

Public headers (`include/umbra/render/backend/camera/`):

- `camera_rays.h`, which explains the pinhole, the thin lens, depth of field and
  the projections:
  - `CameraModel`: the camera as a device reads it for one product. Its
    camera-to-world transforms are typed from camera space to world space.
  - `GenerateRay`: the ray through a pixel, as a point and a direction in world
    space. It is single-source. The pixel's `CameraSamples` say where in the
    pixel the ray passes, which point of the lens it leaves from, and when
    within the shutter it is cast, a `ShutterFraction`.
  - `CameraToNdc`: the projection that says where in the image a point of
    camera space lands, in NDC, as OpenEXR's worldToNDC takes it.
- `camera_model.h`, host code, which explains how the focal length, the film and
  the f-number give the screen window and the lens:
  - `MakeCameraModel`: the camera model of a camera, for the product that
    the frame parameters describe. The host makes it once per product. Its
    frame time is the one place where a `FrameOffset` becomes a
    `ShutterFraction`.

`memory` finds the frame's camera among the cameras a device holds by id.
It makes that camera's model with `MakeCameraModel`
(`include/umbra/device/memory/frame_camera.h`).

The tests are in `tests/render/backend/camera/`.
