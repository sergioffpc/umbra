# commit

The `commit` module works out what changed in the scene since the frame before,
and builds the change set that gives every device that change.

Each device renders from its own copy of the scene
(`docs/adr/0013-devices-render-from-their-own-memory.md`). Once Hydra has synced
the prims into their host copies, a commit prepares what brings the devices'
copies up to date:

1. It compares the synced prims with the ledger, the record of what the devices
   hold after the last commit.
2. It builds the change set: the prims added, updated and removed, each under
   its id. The change set holds views of the host copies, not copies of them.
3. It updates the ledger, from which the next commit starts.
4. It gives the render settings of the frame, which stay on the host.

`session` owns the ledger. Its committer runs the commit once per frame, when
the render delegate calls it (`src/render/frontend/session/README.md`). Each
device commits the change set later, as it moves to the frame.

The module depends on these modules:

- `delegate`, whose synced prims a commit reads
  (`include/umbra/render/frontend/delegate/hydra.h`). Those headers include
  Hydra's, so `commit` is built as `delegate` is, with RTTI and exceptions;
- `scene`, whose host copies the views point into;
- `validation`, for the change set check;
- `camera`, for the camera model of a product;
- `prim` and `product`, for the change set and the render products;
- `math`, `quantity`, `diagnostic` and `core`.

Public headers (`include/umbra/render/frontend/commit/`):

- `commit.h`: what a commit is, and `Commit`, which runs one. When the device
  component logs at debug level, `Commit` checks the change set before any
  device commits it (`include/umbra/device/validation/change_set_check.h`).
- `ledger.h`: the ledger. It holds a table per kind of prim, by key. The file
  explains how ids are given out and reused, and how the readers of a texture
  or a material are counted. The ledger keeps the change set check.
- `views.h`: the change set builder, which turns host copies into the views of
  the change set.
- `commit_cameras.h`: the cameras a commit gives the devices. It also warns of a
  camera whose exposure scale is not finite and positive, which renders at a
  scale of 1.
- `commit_products.h`: the render products of the render settings, which the
  coordinator node writes. It describes the settings prim to `product`, which
  converts it (`include/umbra/contract/product/settings_products.h`). It indexes
  each product's camera and places it at the frame.
- `commit_warnings.h`: the warnings of the commits, each logged once.

Sources (`src/render/frontend/commit/`):

- `commit_textures.h`, `commit_materials.h`, `commit_geometry.h`,
  `commit_lights.h`: what a commit gives the devices of each kind, from the
  synced prims and the ledger.
- `commit_description.h`: the debug description of a commit.
