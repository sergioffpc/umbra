# subdivision

The refinement of subdivision surfaces into triangles, through OpenSubdiv.
A mesh's points can be the control cage of a smooth surface, the limit
surface. The module tessellates each face of the cage on the limit surface.
It dices the surface to the dicing rate, for the view of the active camera
(`docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md`). Devices
receive only the triangles.

The module includes OpenSubdiv and no OpenUSD. It is built without
exceptions and RTTI. It depends on `scene`, for the camera's host copy that
the dicing view is made from
(`include/umbra/render/frontend/scene/host_copy.h`). It also depends on
`prim` and `product`, on `metric` for the count of a cage's triangles, and
on `math`, `quantity` and `core`.

`delegate` calls the module in the sync of a mesh that asks for subdivision
(`src/render/frontend/delegate/subdivided_mesh.h`).

Public headers (`include/umbra/render/frontend/subdivision/`):

- `subdivision.h`: `Refine`, which refines a `Surface` into triangles on
  its limit surface. The file owns the theory of subdivision surfaces: the
  schemes, the creases and the limit surface.
- `dicing.h`: how finely a surface is cut into triangles. An edge is cut
  until it looks shorter than the dicing rate from the active camera. Both
  are lengths on screen, in `Pixels`. An edge's segments are counted as a
  `SegmentCount`. `DicingViewOf` builds the dicing view: the camera and the images
  that the meshes are diced for.

Sources (`src/render/frontend/subdivision/`), behind `subdivision.h`:

- `subdivision_topology.h` describes the cage to OpenSubdiv.
- `subdivision_refiner.h` holds what a refinement keeps from round to
  round.
- `subdivision_stencil.h` holds the limit stencil of a point.
- `subdivision_tessellation.cc` tessellates each face of the cage into
  triangles on the limit surface.

The tests are in `tests/render/frontend/subdivision/`.
