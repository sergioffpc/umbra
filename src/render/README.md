# render

What a render does with a frame once its sample passes are rendered, and
what it measures and says of it, with no OpenUSD and no Hydra: what a render
product and its render vars are, the render buffers a product renders into,
the denoise of a product's color, the files of the render products and how
they are written, the figures of a frame, and the hints those figures fire.
The render delegate and the coordinator of a distributed render, which holds
no scene, share it, and the coordinator denoises and writes the products. It
denoises through the OIDN bridge, `umbra::ext::oidn`, writes the products'
OpenEXR files through the OpenImageIO one, `umbra::ext::oiio`, and depends
on `core`, `device`, whose figures of a commit and of a render node the
frame's figures hold, and those bridges; it reads the color configuration
through the OpenColorIO one, `umbra::ext::ocio`, and writes the report's
JSON through the JSON one, `umbra::ext::json`.

Public headers (`include/umbra/render/`):

- `render_product.h`: a render product as a render writes it, its file,
  framing, samples per pixel and render vars, and a product rendered, its
  vars' pixels; and a product and its vars as authored, before the render
  converts them, which the run's plan reads.
- `checkpoint.h`: a run's states, what asks it to suspend or cancel
  (`RunControl`), and what its checkpoint holds, each product frame's film
  with the ranges of its passes, which the coordinator takes from its
  product films, and `resume` writes.
- `render_vars.h`: what a render var of each source is, in one table: the
  name of its AOV, the source a device renders for it, its channels, what a
  film holds of it and whether the denoise reads it; how a RenderVar prim's
  sourceType,
  sourceName and dataType give its quantity, channels and channel type; and
  the image a render product renders. Its tests are in `tests/render/`.
- `settings_products.h`: the rules that turn a RenderSettings prim into
  render products, in one function over a plain description of the prim,
  which the render delegate fills from Hydra and the coordinator from
  UsdRender read without Hydra: the implicit product, the vars umbra
  renders, the samples per pixel and their default, the data window and
  every check of a product. Its tests are in `tests/render/`.
- `buffer_layout.h`: the render buffers a product renders into, one per
  var and the denoise's inputs, which the render delegate creates and the
  coordinator folds films into.
- `film_color.h`: where a film's light, CIE XYZ, becomes ACEScg, before the
  denoise, the display and the product's file. Its tests are in
  `tests/render/`.
- `product_file.h`, `channels.h`, `frame_rate.h`: a render product's
  OpenEXR file, the names of its channels, and the stage's frame rate as
  the exact fraction the file records.
- `denoiser.h`: the denoise through Open Image Denoise: the GPUs a render
  may denoise on and the one it chooses, its three filters, its buffers and
  its progress.
- `outputs.h`: the files of the render products: their names, with the
  frame expanded and resolved against the render's directory, and the check
  that umbra can write them before the render starts.
- `frame_statistics.h`: the figures of a render: each phase's time and
  sizes, per frame and per render product, and the host's peak RSS, which
  the session keeps as each phase ends.
- `display.h`: `Display`, what shows the products while they render, one
  at a time, which tev implements: fed from the product film after each
  fold.
- `peak_rss.h`: the host's peak RSS, which each frame's figures keep.
- `stage_identity.h`: what makes two processes render the same scene: a
  digest of each layer of the stage and of the color configuration, which
  a checkpoint records and a coordinator compares with each render node's
  before it accepts it; and what differs when they are not the same. Its
  tests are in `tests/render/`.
- `report_json.h`: the JSON of each struct of the frame statistics and of
  a hint, as the report of a render, `stats.<frame>.json`, writes it,
  through the JSON bridge, `umbra::ext::json`.
- `hints.h`: the hints a frame's figures fire, with the state of the
  system, when they show that the render waited on something outside umbra:
  each rule, its thresholds, and the remedy it gives. Its tests are in
  `tests/render/`.
