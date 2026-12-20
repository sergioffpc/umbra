# scene

The host copies: what the stage becomes on the host. A host copy is what a
prim of the render delegate converts its sync into, in umbra's types and
laid out for the devices. The commit hands every device views of the host
copies (`docs/adr/0013-devices-render-from-their-own-memory.md`).

Nothing of OpenUSD is left in a host copy. So the module includes no
OpenUSD header, and is built without exceptions and RTTI. `delegate`,
`subdivision`, `commit` and `session` all include it.

The module depends on `prim`, which owns the layout a host copy has
(`include/umbra/contract/prim/render_data.h`). It depends on `ies`, for the
TILT data that a light's profile holds. It also depends on `product` and
`metric`, and on `math`, `quantity` and `core`.

Public headers (`include/umbra/render/frontend/scene/`):

- `host_copy.h`: the host copies the prims sync into. They hold a mesh and
  its instances, a light and its IES profile, a camera, and a material
  network. The file owns what a host copy is: its layout, the views of it
  that devices get, and its lifetime.
  `AddBytes` counts the bytes a host copy holds, by kind, for the frame's
  statistics (`include/umbra/contract/metric/frame_statistics.h`).
