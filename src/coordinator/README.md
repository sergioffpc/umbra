# coordinator

The coordinator of a distributed render
(`docs/adr/0035-only-the-render-node-renders.md`): what orchestrates it,
with no scene, no render index and no device. It reads the render settings
through the USD bridge, `umbra::ext::usd`, without Hydra, hands out the
passes of each product frame to the render nodes of `remote`, folds their
partial films into one film per product frame, and denoises and writes the
products through `render`. It runs over the connections of `cluster`, and
depends on `core`, `cluster`, `device`, `remote`, `render` and `ext::usd`.
It reaches OpenUSD's headers, so it is built with exceptions and RTTI, as a
bridge is; it must reach no Hydra library, no render delegate and no
device's backend, which `forge lint --only modules` checks.

Public headers (`include/umbra/coordinator/`):

- `coordinator.h`: `Coordinate`, the run of a distributed render with the
  render node that connects first: the run, the frames one after another,
  the blocks of passes from each product frame's counter, sized by the
  render node's rate measured from its partial films and T, the films let
  go one at a time per product and folded as their chunks arrive, the
  display and the progress lines of the product frames, the denoise and
  the products' files of each frame while the next renders; and
  the figures of what it folded, and of the render node that joined. Its
  tests, against a render node of the render delegate in the same process,
  are in `tests/coordinator/`.
- `film_fold.h`: `FilmFold`, the two films of a product, reserved at the
  start of the run for its largest frame, into which each partial film
  folds chunk by chunk, from the current film into the second, the two
  swapping at its end; a film cut short is discarded with the second film,
  and gives back its passes. It grants one render node at a time the right
  to send a film of the product, the others in the order they asked.
- `product_progress.h`: `ProductProgress`, the passes of a product frame
  its progress line counts: those folded, plus, per render node, those its
  heartbeats say it finished that no folded film holds yet; a lost render
  node's are taken back off.
- `products.h`: `ProductsOf`, the render products of a frame as the
  coordinator writes them, read from the RenderSettings prim by the same
  rules the render delegate commits them by.

Private headers (`src/coordinator/`): `film_display.h`, `FilmDisplay`, a
product frame on the display, from its folded film, copied into buffers of
the display's own between two folds, since the films swap at every fold.
