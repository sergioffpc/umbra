# prim

The scene, in the form that the devices receive it. On one side, the render
frontend reads a scene through OpenUSD, and converts it into umbra's own types.
On the other, each device keeps a copy in its own memory, and renders from that
([ADR 0013](../../../docs/adr/0013-devices-render-from-their-own-memory.md)).
This module holds the types that go from the one to the other, and the units and
conventions that both follow.

What goes across is a change set. At each commit, before a frame, it lists the
prims added, updated and removed since the last one. A prim is one thing of the
scene, such as a mesh, a light or a camera. The change set holds views: they
point into the memory of the frontend, and own nothing. `delegate` fills that
memory, `commit` makes the views and the change set, and every device copies
what they show.

To someone new to the module, `render_data.h` and then `change_set.h` explain
the whole.

The module holds no OpenUSD type, and is header-only. It depends on `core`,
`quantity`, `math` and `colorimetry`. Its points and transforms are those of
`math`, typed by their coordinate space
([ADR 0063](../../../docs/adr/0063-points-vectors-and-transforms-carry-their-space.md),
[ADR 0067](../../../docs/adr/0067-the-rest-of-imath-carries-its-space.md)). Its
colors are the `Color` of `colorimetry`. The code of the GPU devices reads these
types too. Where a library has a layout of its own, such as OptiX, the code that
calls it converts.

Public headers (`include/umbra/contract/prim/`):

- `render_data.h`: what render data is, and the conventions of every number in
  it: meters, radians, nits, ACEScg, transforms for row vectors, and the layout
  of the arrays. It includes the view of each kind of prim, from a header of its
  own:
  - `prim_id.h`: the ids that name prims, one type for each kind. `PrimId` is
    any of them, and `IdCount` counts the ids of one kind.
  - `prototype.h`: a mesh of triangles, held once, with its instances, its
    points (`Float3`) and its materials. `PointIndex`, `TriangleIndex`,
    `PointCount` and `FaceCount` number its parts.
  - `instance.h`: an instance, one place where a mesh or a light is shown.
    `InstanceIndex` and `InstanceCount` number the instances.
  - `primvar.h`: a primvar, values that vary over a mesh, and its rate: whether
    there is one per point, per face, per corner or for the whole mesh.
    `ComponentCount` counts the numbers of each value.
  - `emission.h`: the light that a mesh gives off, and whether a light is
    divided by its size.
  - `light.h`: a light, with its six shapes and its IES profile, and the portal,
    which marks an opening that a dome light shines through.
  - `material_network.h`: a material, as nodes with parameters and connections.
    A `NodeIndex` names a node by its position.
  - `texture.h`: an image file, with the color space of its pixels.
  - `camera.h`: a camera, with its film, its lens and its projection.

  It also includes the color, from `include/umbra/base/colorimetry/color.h`.
- `change_set.h`: the change set, and the change flags that say which members of
  a prototype an update gives. `kPrototypeMemberChanges` says the same for each
  member. The change set check of `validation` updates its records by it.
- `members.h`: member lists. Each struct names its members once, as `Members`,
  for the code that visits every member. That is the digest of the change set
  check (`src/device/validation/check_digest.h`). A member that is added to a
  struct, and not to its list, fails to compile.

Some of what a view holds is not rendered. No device reads the texels of a
texture, the portals of a dome, the light of a mesh, the sidedness of a mesh, or
its normals and other primvars. The header of each says so.

The tests are in `tests/contract/prim/`.
