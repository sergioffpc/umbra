# commit

The commit of the host copies to the devices, as the change set. It runs
once Hydra has synced the prims into their host copies
(`docs/adr/0013-devices-render-from-their-own-memory.md`). A commit compares
the synced prims with the ledger, what the devices hold after the last
commit. It builds the differences as views of the host copies. It also
gives the render settings of the render, which stay on the host.

The module depends on `delegate`, whose synced prims a commit reads
(`include/umbra/render/frontend/delegate/hydra.h`). Those headers include
Hydra's, so the module is built as `delegate` is, with RTTI and exceptions.
It depends on `scene`, whose host copies the views point into. It depends
on `validation`, for the change set check, and on `camera`, for the camera
model of a product. It also depends on `prim` and `product`, and on `math`,
`diagnostic` and `core`.

`session` owns the ledger. Its committer runs the commit once per frame,
when the render delegate calls it (`src/render/frontend/session/README.md`).

Public headers (`include/umbra/render/frontend/commit/`):

- `commit.h`, `views.h`: the commit of the host copies to the devices, as
  the change set. When the device component logs at debug level, the
  change set is checked before any device commits it
  (`include/umbra/device/validation/change_set_check.h`).
- `ledger.h`: the ledger, what the devices hold after a commit. The next
  commit starts from it. It holds a table per kind of prim, by key, with
  dense ids. It keeps the change set check when the device component logs
  at debug level.
- `commit_cameras.h`: the cameras a commit gives the devices, from the
  synced prims and the ledger. It also warns of a camera whose exposure
  scale is not finite and positive, which renders at a scale of 1.
- `commit_products.h`: the render products the render settings commit, as
  the coordinator node writes them. It describes the settings prim to
  `product`, which converts it
  (`include/umbra/contract/product/settings_products.h`). It indexes each
  product's camera and places it at the frame.
- `commit_warnings.h`: the warnings of the commits, each logged once.

Sources (`src/render/frontend/commit/`):

- `commit_textures.h`, `commit_materials.h`, `commit_geometry.h`,
  `commit_lights.h`: what a commit gives the devices of each kind, from the
  synced prims and the ledger.
- `commit_description.h`: the debug description of a commit.
