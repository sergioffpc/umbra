# camera

The rays a camera casts through the pixels of a render product: the
pinhole, the thin lens and the orthographic projection, from pixel to
screen to camera to world space.

It depends on `device`, for the camera and the image the render data
describe, and on `math` and `core`; the devices' backends depend on it
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`). The camera model and the rays are single-source: clang compiles
them into the CPU devices and nvcc into the GPU devices' kernels, and the
GPU module builds `camera_rays.cc` in.

Public headers (`include/umbra/camera/`):

- `camera_rays.h`: `CameraModel`, the camera as a device reads it for
  one product, its camera-to-world transforms typed from camera to world
  space;
  `GenerateRay`, single-source, the ray through a pixel at its
  `CameraSamples`, a point and a direction in world space: the pixel
  filter's offset, the point of a thin lens and the time within the
  shutter; and `CameraToNdc`, OpenEXR's worldToNDC.
- `frame_camera.h`: host code, once per product: `MakeCameraModel`, the
  camera model of a camera for the product the frame parameters describe,
  and `FrameCameraModel`, how a device makes it from the cameras it holds
  by id.
