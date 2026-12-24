# pixel

`pixel` turns a device's samples into the pixels of its device film. A sample
is the light that one ray from the camera brings back. A pixel is the mean of
many samples. The module answers two questions:

- Where around the pixel's center does each sample land? The pixel filter
  decides it.
- How do the samples get into the film? The accumulation takes each batch of
  them into every plane of the film.

To someone new to these ideas, `pixel_filter.h` teaches what a pixel filter is
and how samples are drawn from it. `accumulation.h` teaches how a pixel gathers
its samples batch by batch.

The module is header-only and single-source
(`include/umbra/base/core/single_source.h`). clang compiles it into the CPU
devices, and nvcc into the GPU devices' kernels. The module depends on
`film`, `product`, `colorimetry`, `math`, `quantity` and `core`. `film` owns
the film layout and the running mean
(`include/umbra/contract/film/film_layout.h`), because the host's merge, the
render node and the coordinator node read them too. This module holds what
only a device renders with
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/render/backend/pixel/`):

- `pixel_filter.h`: the pixel filter, a Blackman-Harris window 1.5 pixels
  wide.
  - Samples fall more thickly where the filter weighs more. This is filter
    importance sampling, and it lets every sample count the same.
  - `SamplePixelFilter` turns a random number into an offset from the pixel's
    center. It inverts the filter's cumulative distribution by Newton's
    method.
  - The method starts from a table of the inverse, which the compiler
    computes. The table is a constant of the program on the CPU, and lies in
    the GPU module's global memory on a GPU.
- `pixel_filter_cumulative.h`: the filter's cumulative distribution and its
  slope, which each Newton step takes. Below a quarter of the width they
  come from Taylor series. Beyond, they come from one sine and one cosine.
  The file states their error.
- `accumulation.h`: how a device takes a batch of a pixel's samples into its
  film.
  - `PixelValue` is the mean of the batch. It holds one value per quantity a
    render var holds. Its light is in CIE XYZ, and its albedo is a `Color`.
    Its normal is the mean of the samples' normals, a `math::Vector` of the
    world.
  - `ChannelsOf` returns the channels that a `PixelValue` gives one var, as
    `PixelChannels`.
  - `Exposed` scales the light of a `PixelValue` by the camera's exposure.
  - `AccumulatePixel` takes a `PixelValue` into each plane of the film by the
    running mean, weighted by the pixel's own count.
