# camera

The rays a camera casts through the pixels of a render product. The module
covers the pinhole, the thin lens and the orthographic projection. A ray
goes from pixel to screen, to camera space, to world space.

The module depends on `prim`, for the camera that the render data describe.
It depends on `product`, for the image and the frame parameters. It also
depends on `math`, `quantity` and `core`. It includes nothing of the group
`device`. The device backends `cpu` and `gpu` depend on it, and so do
`integrator`, `memory` and `commit`
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

The camera model and the rays are single-source. clang compiles them into
the CPU devices, and nvcc into the GPU devices' kernels. The GPU module
builds `camera_rays.cc` in.

Public headers (`include/umbra/render/backend/camera/`):

- `camera_rays.h`:
  - `CameraModel`: the camera as a device reads it for one product. Its
    camera-to-world transforms are typed from camera space to world space.
  - `GenerateRay`: the ray through a pixel, at the pixel's
    `CameraSamples`, as a point and a direction in world space. It is
    single-source. The samples give the pixel filter's offset, the point of
    a thin lens and the time within the shutter, a `ShutterFraction`.
  - `CameraToNdc`: the camera's projection to NDC, as OpenEXR's worldToNDC
    takes it.
- `camera_model.h`, host code, once per product:
  - `MakeCameraModel`: the camera model of a camera, for the product that
    the frame parameters describe. Its frame time is the one place where a
    `FrameOffset` becomes a `ShutterFraction`.

`memory` finds the frame's camera among the cameras a device holds by id.
It makes that camera's model with `MakeCameraModel`
(`include/umbra/device/memory/frame_camera.h`).

The tests are in `tests/render/backend/camera/`.
