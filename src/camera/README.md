# camera

The rays a camera casts through the pixels of a render product. The module
covers the pinhole, the thin lens and the orthographic projection. A ray
goes from pixel to screen, to camera space, to world space.

The module depends on `device`, for the camera and the image that the
render data describe. It also depends on `math` and `core`. The devices'
backends depend on it
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

The camera model and the rays are single-source. clang compiles them into
the CPU devices, and nvcc into the GPU devices' kernels. The GPU module
builds `camera_rays.cc` in.

Public headers (`include/umbra/camera/`):

- `camera_rays.h`:
  - `CameraModel`: the camera as a device reads it for one product. Its
    camera-to-world transforms are typed from camera space to world space.
  - `GenerateRay`: the ray through a pixel, at the pixel's
    `CameraSamples`, as a point and a direction in world space. It is
    single-source. The samples give the pixel filter's offset, the point of
    a thin lens and the time within the shutter.
  - `CameraToNdc`: the camera's projection to NDC, as OpenEXR's worldToNDC
    takes it.
- `camera_model.h`, host code, once per product:
  - `MakeCameraModel`: the camera model of a camera, for the product that
    the frame parameters describe.
- `frame_camera.h`, host code for the devices, once per product. It finds
  the frame's camera among the cameras a device holds by id, and makes
  that camera's model. It is the module's one file that reads a device's
  id table.
