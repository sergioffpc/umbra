# render

What a render does with a frame once its sample passes are rendered, and what
it measures and says of the frame. The module uses no OpenUSD and no Hydra. It
holds:

- what a render product and its render vars are;
- the render buffers a product renders into;
- the denoise of a product's color;
- the files of the render products, and how they are written;
- the figures of a frame, and the hints those figures fire.

The render delegate and the coordinator node of a distributed render share
the module. The coordinator node holds no scene. It denoises and writes the
products through `render`.

The module depends on `core`, `device` and `math`. The frame's figures hold
`device`'s figures of a commit and of a render node. It also depends on four
bridges:

- `umbra::ext::oidn`, the OIDN bridge, which denoises;
- `umbra::ext::oiio`, the OpenImageIO bridge, which writes the products'
  OpenEXR files;
- `umbra::ext::ocio`, the OpenColorIO bridge, which reads the color
  configuration;
- `umbra::ext::json`, the JSON bridge, which writes the report's JSON.

Public headers (`include/umbra/render/`). The tests of `render_vars.h`,
`settings_products.h`, `buffer_layout.h`, `film_color.h`, `outputs.h`,
`stage_identity.h` and `hints.h` are in `tests/render/`.

- `render_product.h`: a render product and its vars.
  - A render product as a render writes it: its file, framing, samples per
    pixel and render vars.
  - A rendered product: its vars' pixels.
  - A product and its vars as authored, before the render converts them.
    The run's plan reads them.
- `render_vars.h`: the table of render vars, one row a source.
  - A row gives the AOV name, the source a device renders, the channels,
    what a film holds and whether the denoise reads the var.
  - A RenderVar prim's sourceType, sourceName and dataType give the var's
    source, channels and channel type.
  - The image a render product renders.
- `settings_products.h`: the rules that turn a RenderSettings prim into
  render products.
  - One function applies them over a plain description of the prim. The
    render delegate fills the description from Hydra. The coordinator node
    fills it from UsdRender, read without Hydra.
  - The rules cover the implicit product, the vars umbra renders, the
    samples per pixel and their default, the data window and every check of
    a product.
- `buffer_layout.h`: the render buffers a product renders into. There is one
  per var, plus the denoise inputs. The render delegate creates them. The
  coordinator node folds films into them.
- `film_value.h`: what a render var's plane of a film holds. It is the var's
  own channels, or light in CIE XYZ.
- `film_color.h`: where a film's light, in CIE XYZ, becomes ACEScg. The
  change comes before the denoise, the display and the product's file.
- `product_file.h`: a render product's OpenEXR file.
- `channels.h`: the names of the channels of a var's layer.
- `frame_rate.h`: the stage's frame rate, as the exact fraction the file
  records.
- `denoiser.h`: the denoise through Open Image Denoise. It covers the GPUs
  a render may denoise on and the one it chooses, the three filters, the
  buffers and the progress.
- `outputs.h`: the files of the render products.
  - Their names, with the frame expanded and resolved against the render's
    directory.
  - The check that umbra can write them, before the render starts.
- `checkpoint.h`: a run's state, and its checkpoint.
  - The states of a run, and `RunControl`, which asks a run to suspend or
    cancel.
  - What a checkpoint holds: each product frame's film, with its pass
    ranges. The coordinator node takes them from its product films. `resume`
    writes the checkpoint.
- `frame_statistics.h`: the figures of a render. They hold each phase's
  time and sizes, per frame and per render product, and the host's peak
  RSS. The session keeps them as each phase ends.
- `peak_rss.h`: the host's peak RSS, which each frame's figures keep.
- `display.h`: `Display`, which shows the products while they render, one
  at a time. tev implements it. A local render feeds it from its render
  buffers. A distributed render feeds it the product film after each fold.
- `stage_identity.h`: what makes two processes render the same scene.
  - The stage identity is a digest of each layer of the stage, and of the
    color configuration.
  - A checkpoint records it. A coordinator node compares it with each render
    node's before it accepts the render node.
  - When two identities differ, it says what differs.
- `report_json.h`: the JSON of each struct of the frame statistics, and of
  a hint. The report of a render, `stats.<frame>.json`, writes it through
  the JSON bridge.
- `hints.h`: the hints that a frame's figures fire. A hint fires when the
  figures show that the render waited on something outside umbra. The
  header gives each rule, its thresholds, the state of the system it
  reports, and the remedy it gives.
