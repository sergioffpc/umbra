# subdivision

A mesh can describe a smooth surface with few points. The points and the
faces between them are a cage, and the smooth surface that the cage stands
for is its limit surface. The devices render only triangles. So this module
covers the limit surface with triangles, through the OpenSubdiv library.

The module makes the triangles as large as they may be without looking flat.
It cuts each edge of the cage into segments that look no longer than the
dicing rate, 1 pixel by default, from the active camera. This is called dicing
([ADR 0016](../../../../docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md)).
A surface near the camera gets many triangles, and a distant one gets few.

`delegate` calls the module in the sync of a mesh that asks for subdivision
(`src/render/frontend/delegate/subdivided_mesh.h`):

1. `DicingViewOf` makes the dicing view of a frame, from the camera and the
   images.
2. `LargestViewpoint` finds the instance of the mesh that looks largest from
   the camera.
3. `Refine` cuts the mesh into triangles, for that instance.

The module includes OpenSubdiv and no OpenUSD. It is built without
exceptions and RTTI. It depends on:

- `scene`, for the camera's host copy that the dicing view is made from
  (`include/umbra/render/frontend/scene/host_copy.h`);
- `prim`, `product` and `metric`: `metric` counts a cage's triangles;
- `math`, `quantity` and `core`.

Public headers (`include/umbra/render/frontend/subdivision/`):

- `subdivision.h`: `Refine`, which refines a `Surface` into triangles on
  its limit surface. The file explains subdivision surfaces: the schemes, the
  creases, the limit surface and its stencils.
- `dicing.h`: how finely a surface is cut. The file explains the length of
  an edge on screen and the dicing rate, both in `Pixels`. An edge's
  segments are counted as a `SegmentCount`.

Sources (`src/render/frontend/subdivision/`):

- `dicing.cc` measures edges on screen, and finds the viewpoint that shows the
  mesh largest.
- `subdivision.cc` finds how many segments each edge is cut into, in rounds.
- `subdivision_tessellation.cc` cuts each face into triangles on the limit
  surface, with no crack between two faces.
- `subdivision_topology.h` describes the cage to OpenSubdiv.
- `subdivision_refiner.h` holds what a refinement keeps from round to
  round.
- `subdivision_stencil.h` holds the limit stencil of a point.

The tests are in `tests/render/frontend/subdivision/`.
