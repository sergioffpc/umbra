# prim

The `prim` module holds what a device builds its render data from. That is
the views of each kind of prim, and the change set that hands them over at
a commit (`docs/adr/0013-devices-render-from-their-own-memory.md`). Inside
a render node, the render frontend, the render backend and the devices
agree on it.

The module holds no OpenUSD type and owns no host copy. `delegate` converts
what its prims sync into the host copies of `scene`. At each commit,
`commit` hands every device views of them.

The module is header-only. It depends on `core`, `quantity`, `math` and
`colorimetry`. Its points, vectors, directions, normals, boxes and
transforms are `math`'s, typed by their coordinate space
(`docs/adr/0063-points-vectors-and-transforms-carry-their-space.md`,
`docs/adr/0067-the-rest-of-imath-carries-its-space.md`). Its colors are the
`Color` of `colorimetry`. The single-source code compiles these types for
the GPU too. Where the code crosses to a device's own layout, such as
OptiX's `float3`, it converts to that layout.

Public headers (`include/umbra/contract/prim/`):

- `render_data.h`: the views of what a device builds its render data from.
  They hold prototypes with their instances, lights, cameras, material
  networks and textures. A dense id per kind names each prim. The header owns
  the units and conventions of render data:
  - Each attribute is one array, and every numeric array is aligned to
    16 bytes.
  - Points are `Float3`: an object-space point of `math`, padded to a
    16-byte stride. Each motion sample has one array of points.
  - Transforms are `math`'s, in double, for row vectors. Each is typed from
    the object's, the light's or the camera's space to world space.
  - Each struct lists its members beside its definition.

  `render_data.h` includes the views of each kind from a header of its own:
  - `prim_id.h`: the dense id of each kind of prim, and `PrimId`, any of
    them. `IdCount` counts the ids of one kind.
  - `primvar.h`: a primvar, and the rates its values map at: per point, per
    face, per corner or for the whole mesh. `ComponentCount` counts the
    numbers of each value.
  - `instance.h`: an instance, a placement of a prototype or of a light.
    Its transforms are typed from the object's or the light's space to world
    space. `InstanceIndex` and `InstanceCount` number the instances.
  - `emission.h`: the light a mesh's surface emits, and whether an emission
    is normalized by its light's size.
  - `prototype.h`: a prototype, a triangle mesh with its instances, its
    `Float3` points and its triangles. `PointIndex`, `PointCount` and
    `FaceCount` number a mesh's points and source faces.
  - `texture.h`: a texture, a file with the color space of its texels.
  - `material_network.h`: a material network, with its nodes, parameters and
    connections. A `NodeIndex` names a node by its position.
  - `light.h`: a light, its six shapes, the portal, and its IES profile.
  - `camera.h`: a camera and its projection.

  It also includes the color of render data, a color in ACEScg, from
  `include/umbra/base/colorimetry/color.h`.
- `change_set.h`: the change set of a commit. It lists the prims added,
  updated and removed, by id. An updated prototype carries change flags.
  `kPrototypeMemberChanges` gives the flags of each member of a prototype.
  The change set check of `validation` reads them to apply an update in
  part.
- `members.h`: member lists. Each struct of `render_data.h` and
  `change_set.h` names its members once, as `Members`. The walks that visit
  every member use the list: the wire's encoder and decoder, and the change
  set check's digest. A list binds its struct with a structured binding. A
  member added to the struct and not to its list fails to compile. Each walk
  also checks, at compile time, that the list hands on every member it binds
  (`ListsEveryMember`).

The tests are in `tests/contract/prim/`.
