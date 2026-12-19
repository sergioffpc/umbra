# image

The `image` module makes the image that a render product becomes, once its
film is folded. It converts the film's light to ACEScg, denoises the color,
and writes the product's OpenEXR file. It also holds the display, which
shows a product while it renders. The module uses no OpenUSD and no Hydra.

The coordinator node of `run` denoises, writes and shows the products
through `image`. `apps/umbra` implements the display with tev
(`apps/umbra/tev.h`).

The module depends on `core`, `quantity`, `identity`, `diagnostic`, `math`
and `colorimetry`, of `base`, and on `product`, of `contract`. It also
depends on two bridges:

- `umbra::base::bridge::oidn`, the OIDN bridge, which denoises;
- `umbra::base::bridge::oiio`, the OpenImageIO bridge, which writes the
  products' OpenEXR files.

Public headers (`include/umbra/coordinator/image/`). The test of
`film_color.h` is in `tests/coordinator/image/`.

- `film_color.h`: where a film's light, in CIE XYZ, becomes ACEScg. The
  change comes before the denoise, the display and the product's file.
  `ShowPlane` makes the change. The `FilmValue` of `product` says which
  planes hold light (`include/umbra/contract/product/film_value.h`).
- `denoiser.h`: the denoise through Open Image Denoise. It covers the GPUs
  a render may denoise on and the one it chooses, the three filters, the
  buffers and the progress.
- `product_file.h`: a render product's OpenEXR file.
- `channels.h`: the names of the channels of a var's layer.
- `frame_rate.h`: the stage's frame rate, as the exact fraction the file
  records, a `quantity::Rational`.
- `display.h`: `Display`, which shows the products while they render, one
  at a time. tev implements it. A local render feeds it from its render
  buffers. A distributed render feeds it the product film after each fold.
