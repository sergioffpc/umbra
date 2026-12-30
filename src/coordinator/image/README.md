# image

How a finished render becomes an image file. The coordinator node, the process
that directs a render, adds up what the render nodes send into a product film:
the memory that holds one image while it renders
([film_layout.h](../../../include/umbra/contract/film/film_layout.h)). This
module takes it from there.

## From a film to a file

1. **Color.** A film holds light as CIE XYZ. The module turns it into ACEScg,
   the red, green and blue of the image files.
2. **Denoise.** The color still has noise, the grain of a render with few
   samples. When the product asks for a denoised color, the module computes one
   with Open Image Denoise, on the CPU.
3. **File.** The module writes the product's OpenEXR file: the pixels, and what
   a later program needs to know of them. That is the names of the channels,
   what the colors mean, where the camera stood, the time code and the frame
   rate.

The module also holds the display, the interface through which a viewer shows an
image while it still renders.

The coordinator node calls the module: `src/coordinator/run/frame_write.h` for
the denoise and the file, and `src/coordinator/run/film_display.h` for the
display. `apps/umbra/tev.h` implements the display with the viewer tev. The
module `denoise` (`src/denoise/`) calls its denoiser for `umbra denoise`.

## The module

It depends on these modules:

- `core`, `quantity`, `identity`, `diagnostic`, `machine`, `math` and
  `colorimetry`, of `base`;
- `product`, of `contract`;
- `umbra::base::bridge::oidn`, the bridge to Open Image Denoise;
- `umbra::base::bridge::oiio`, the bridge to OpenImageIO, which writes the
  OpenEXR files.

It uses no OpenUSD and no Hydra.

Public headers (`include/umbra/coordinator/image/`):

- `film_color.h`: `ShowPlane`, which turns the light of a film into ACEScg. This
  file owns when that happens, and why so late.
- `denoiser.h`: `Denoiser`. This file owns what denoising is, and how the albedo
  and the normal help it. A `Denoiser` can also run on a GPU. The coordinator
  node has no GPU to give it, and `umbra denoise` gives it one when
  `--devices` names GPUs.
- `product_file.h`: `WriteProduct`, which writes a render product's file. This
  file says what is in it, and what happens when the write fails.
- `channels.h`: `ChannelNames`, the names of a render var's channels, the same
  in the file and on the display.
- `frame_rate.h`: `FrameRateOf`, which turns the stage's rate into the exact
  fraction that the file holds.
- `display.h`: `Display`, which shows the products while they render, one at a
  time.
- `lit_pixels.h`: `CountLitPixels`, the pixels of a color that hold light,
  which the report of a frame keeps. This file owns why only the red, the green
  and the blue count.

The tests are in `tests/coordinator/image/`. They cover `film_color.h`,
`product_file.h` and `lit_pixels.h`.
