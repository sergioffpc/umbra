# film

How a device's samples become a pixel of its film: the pixel filter each
sample is placed by, and the accumulation of a batch of a pixel's samples
into every plane of the film.

Header-only and single-source: clang compiles it into the CPU devices and
nvcc into the GPU devices' kernels. It depends on `device`, which owns the
film's layout and the running mean (`include/umbra/device/film_layout.h`)
because the host's merge, the render node and the coordinator read them
too; this module is what only a device renders with (`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).

Public headers (`include/umbra/film/`):

- `pixel_filter.h`: the pixel filter: Blackman-Harris, 1.5 pixels wide,
  sampled by filter importance sampling, so every sample weighs the same.
- `accumulation.h`: `PixelValue`, the mean of a batch of a pixel's
  samples, one value per quantity a render var holds, its light in CIE XYZ;
  `ChannelsOf`, the
  channels it gives a var, as `PixelChannels`; and `AccumulatePixel`,
  which takes it into each plane of the film by the running mean, weighted
  by the pixel's own count.
