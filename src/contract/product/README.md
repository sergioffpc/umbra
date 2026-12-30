# product

A render writes image files, the render products. The `product` module says what
a render product is: which quantities it holds for each pixel, which pixels it
covers, and what its file is called. It also holds the frame parameters, what a
device is told for each product that it renders.

Three sides share these types:

- The render nodes, the processes that render, read the render settings of a
  scene through Hydra, OpenUSD's interface to renderers.
- The coordinator node, the process that directs the render, reads the same
  settings without Hydra. It merges the films of the render nodes, and writes
  the files.
- The devices, CPUs and GPUs, render from the frame parameters.

The render nodes send their films as bare numbers, one plane after another. If a
render node and the coordinator node had read the settings in two ways, the
coordinator node would take one plane for another. So both only describe what
they read, and this module makes the products from the description, by one set of
rules ([ADR 0035](../../../docs/adr/0035-only-the-render-node-renders.md)).

The module uses no OpenUSD and no Hydra. It depends on `core`, `quantity`,
`math` and `prim`. From `prim` it takes the id by which the frame parameters name
a camera.

Each header explains its idea in full. This page says where to find what.

Public headers (`include/umbra/contract/product/`):

- What a product holds:
  - `render_vars.h`: what render products, render vars, channels, alpha and light
    path expressions are. It holds the table of render vars, with one row per
    source. A row gives the var's name in Hydra, what a device renders for it,
    its channels and what a film holds. It also says which var names umbra
    keeps for the layers that it adds (`IsReservedVarName`). The file also
    reads a RenderVar prim's `sourceType`, `sourceName` and `dataType`.
  - `film_value.h`: whether a plane of a film holds a var's own channels, or
    light in CIE XYZ. `include/umbra/coordinator/image/film_color.h` turns that
    light into ACEScg.
  - `render_product.h`: the types of a product. `PlannedProduct` is the product
    as the scene writes it, `RenderProduct` is ready to render, and
    `RenderedProduct` has its pixels.
- How a product comes from the scene:
  - `settings_products.h`: `ProductsOf`, the rules that turn a description of
    the render settings into products. They cover the product of settings that
    name none, the vars that umbra renders, the samples per pixel, the data
    window, and which settings cannot be rendered, a var of a reserved name
    among them.
  - `image.h`: which pixels a product covers, and how the camera's aperture
    conforms to an image of another shape. It explains pixel coordinates and
    NDC.
  - `crop.h`: the crop of `umbra render --crop`, a rectangle of the image that
    one run renders. `ProductsOf` narrows each product's data window to it.
  - `image_tiles.h`: the image tiles of a product, their size, and the image
    tile order, the path along which `NumberImageTiles` numbers them. A
    stage chooses the order with `umbra:imageTileOrder`, which
    `settings_products.h` reads. The coordinator node and the devices both
    use it. It also owns the `Zone`, a run of image tiles with consecutive
    numbers, which the coordinator node hands out with every pass left of
    its image tiles.
  - `outputs.h`: the names of the files, with the frame's number in them, and
    the check that they can be written.
- How a product is rendered:
  - `buffer_layout.h`: the render buffers that a product needs, one per var.
    The render task
    of `session` creates them. The coordinator node plans the product's film
    from the same list.
  - `frame_parameters.h`: the frame parameters, and what the shutter is. A
    device reads them only while it renders the product. So the module for GPUs
    gets pointers to them, and no copy (`include/umbra/device/gpu/module_abi.h`).
  - `film_schedule.h`: how the devices are asked for their films while they
    still render. `CopyRequest` is the request. `FilmSchedule` raises it on a
    render node when a partial film is due.
    `include/umbra/contract/film/host_film.h` owns what a device hands over, and
    how the films merge.

The tests are in `tests/contract/product/`.
