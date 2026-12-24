# scene

The scene, in umbra's own form, on its way from Hydra to the devices. Hydra
hands umbra the prims of a USD stage in OpenUSD's types. The render delegate
converts each prim once, into a host copy: umbra's types, meters, triangles,
and the memory layout that the devices use. All the host copies together are
the scene.

A host copy lives for a short time. The commit gives every device views of the
host copies, and each device copies what the views show into its own memory.
Once every device has done so, the host copies are freed
([ADR 0013](../../../../docs/adr/0013-devices-render-from-their-own-memory.md)).

`delegate` fills the host copies, `commit` makes the views of them, and
`session` counts their bytes. `subdivision` reads a camera's host copy to
choose the size of its triangles. Nothing of OpenUSD is left in a host copy, so
the module includes no OpenUSD header, and is built without exceptions and
RTTI.

The module depends on `prim`, which owns the layout of a host copy
(`include/umbra/contract/prim/render_data.h`). It depends on `ies`, for the
TILT data of a light's profile. It also depends on `product` and `metric`, and
on `math`, `quantity` and `core`.

Public headers (`include/umbra/render/frontend/scene/`):

- `host_copy.h`: the host copies of a mesh and its instances, of a light and
  its IES profile, of a camera, and of a material network. The file owns what
  a host copy is: its layout, the views of it that devices get, and its
  lifetime. `AddBytes` counts the bytes a host copy holds, by kind, for the
  frame's statistics (`include/umbra/contract/metric/frame_statistics.h`).
