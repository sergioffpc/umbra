# product

The `product` module holds what a render product is, as every part of umbra
reads it. It holds a product's render vars, its image, its render buffers
and the name of its file. It also holds the frame parameters a device
renders the product with. The module uses no OpenUSD and no Hydra.

A render node and the coordinator node share the module. Each describes the
stage's RenderSettings prim to it, and both get the same products. So a
render node's partial film and the coordinator node's product film agree
plane for plane (`docs/adr/0035-only-the-render-node-renders.md`).

The module depends on `core`, `quantity`, `math` and `prim`. The frame
parameters name a camera by its id of `prim`.

Public headers (`include/umbra/contract/product/`):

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
- `film_value.h`: what a render var's plane of a film holds. It is the var's
  own channels, or light in CIE XYZ.
  `include/umbra/coordinator/image/film_color.h` owns where that light
  becomes ACEScg.
- `settings_products.h`: the rules that turn a RenderSettings prim into
  render products.
  - One function applies them over a plain description of the prim.
    `delegate` fills the description from Hydra. The coordinator node fills
    it from UsdRender, read without Hydra.
  - The rules cover the implicit product, the vars umbra renders, the
    samples per pixel and their default, the data window and every check of
    a product.
- `image.h`: the image of a render product. It gives the resolution and the
  data window: the pixels whose centers lie in its dataWindowNDC. It gives
  the quantity each render var holds (color, depth, normal and albedo). It
  says how a camera's aperture conforms to the image.
- `buffer_layout.h`: the render buffers a product renders into. There is one
  per var, plus the denoise inputs. The render task of `session` creates
  them. The coordinator node folds films into them.
- `frame_parameters.h`: the frame parameters a device receives for each
  render product, besides render data. They hold:
  - the frame's number in the run, which draws its samples;
  - the shutter, as two `FrameOffset`s, the camera and the image;
  - the samples per pixel and the render vars to fill;
  - when the device copies its device film to the host.

  A device reads them only during its render of the product. So they cross
  the GPU module's ABI as views (`include/umbra/device/gpu/module_abi.h`).
- `film_schedule.h`: how the host asks the devices for their films while
  they render a product. The frame parameters carry both of its classes.
  - `CopyRequest`: the request itself. A device reads it once per batch,
    and answers after the batch it is rendering.
  - `FilmSchedule`: what raises the request on a render node, when a
    partial film is due. With it, a device answers by swap and zero.

  `include/umbra/contract/film/host_film.h` owns what a device hands over,
  and the merge of the films.
- `outputs.h`: the files of the render products.
  - Their names, with the frame expanded and resolved against the render's
    directory.
  - The check that umbra can write them, before the render starts.

The tests are in `tests/contract/product/`.
