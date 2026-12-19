# pixel

The `pixel` module turns a device's samples into a pixel of its device film.
It holds the pixel filter that places each sample. It also holds the
accumulation of a batch of a pixel's samples into every plane of the film.

The module is header-only and single-source. clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. The module depends on
`film`, `product`, `colorimetry`, `math`, `quantity` and `core`. `film` owns
the film layout and the running mean
(`include/umbra/contract/film/film_layout.h`), because the host's merge, the
render node and the coordinator node read them too. This module holds what
only a device renders with
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/render/backend/pixel/`):

- `pixel_filter.h`: the pixel filter. It is a Blackman-Harris window, 1.5
  pixels wide. Filter importance sampling draws from it, so every sample
  weighs the same. `SamplePixelFilter` inverts the filter's cumulative
  distribution by Newton's method, from a table of the inverse that the
  compiler computes. The table is a constant of the program on the CPU, and
  of the GPU module's global memory on a GPU.
- `pixel_filter_cumulative.h`: the filter's cumulative distribution and its
  slope, which each Newton step takes. Below a quarter of the width they
  come from Taylor series. Beyond, they come from one sine and one cosine.
  The file states their error.
- `accumulation.h`: `PixelValue`, the mean of a batch of a pixel's samples.
  A `PixelValue` holds one value per quantity a render var holds, with its
  light in CIE XYZ. Its albedo is a `Color`. Its normal is the mean of the
  samples' normals, a `math::Vector` of the world. `ChannelsOf` returns the
  channels that a `PixelValue` gives one var, as `PixelChannels`. `Exposed`
  scales the light of a `PixelValue` by the camera's exposure.
  `AccumulatePixel` takes a `PixelValue` into each plane of the film by the
  running mean, weighted by the pixel's own count.
