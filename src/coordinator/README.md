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
  the blocks of passes from each product frame's counter, the fold of the
  partial films as they arrive, the denoise and the products' files; and
  the figures of what it folded, and of the render node that joined. Its
  tests, against a render node of the render delegate in the same process,
  are in `tests/coordinator/`.
- `products.h`: `ProductsOf`, the render products of a frame as the
  coordinator writes them, read from the RenderSettings prim by the same
  rules the render delegate commits them by.
