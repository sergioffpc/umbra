# Subdivision surfaces are diced in the sync, by their size on screen

It is revised by
docs/adr/0049-a-camera-is-a-thin-lens-or-a-lens-prescription.md. Under that
ADR, a length on screen is scaled by the pixels per radian the camera
reports, not by a pinhole's. For a lens, that is the largest over its
image. For a panoramic projection, it is the angular resolution.

A mesh whose `subdivisionScheme` is `catmullClark`, `loop` or `bilinear`
stands for its limit surface. umbra renders that surface as triangles. It
refines them from the cage on the host, in the mesh's Hydra sync. The host
copy holds those triangles. Devices receive them as they receive any
mesh's. So Embree and OptiX need no new primitive, and the render pass
never evaluates a patch
(docs/adr/0013-devices-render-from-their-own-memory.md).

## Refinement

OpenSubdiv builds a topology refiner from the cage. These parts of the
cage map onto the refiner's options and its topology:
`subdivisionScheme`, `interpolateBoundary`,
`faceVaryingLinearInterpolation`, `triangleSubdivisionRule`, creases,
corners and holes. OpenSubdiv's `Bfr` surfaces are then evaluated and
tessellated face by face:

- Each edge of the cage is cut into as many segments as its length on
  screen needs. Faces that share an edge share its points, so the
  surface is watertight.
- A face's points, normals and primvars are evaluated on its limit
  surface:
  - vertex primvars and normals through the same stencils as the points;
  - varying primvars linearly;
  - face-varying primvars through their own channel.
- A face whose triangles still have an edge longer than the rate is cut
  further, for a few rounds at most.

Normals and face-varying primvars are given per triangle corner, so that
a crease shades sharp. Each triangle keeps its source face. Ptex can map a
hit from that face once umbra reads Ptex textures.

## The dicing rate

The dicing rate is `umbra:dicingRate` on the render settings, in pixels,
1 by default. Nothing overrides it per mesh. An edge's length on screen
comes in three steps:

1. Take its length, in world space.
2. Divide it by its distance from the eye, no closer than the near plane.
3. Scale it by the pixels per radian of the largest image that sees through
   the settings' camera.

For an orthographic camera, it is the length scaled by the pixels per
meter. Foreshortening is ignored. So a surface seen at a grazing angle, or
in a reflection, is diced as finely as one that faces the camera.

A mesh is diced once for all of its instances. Its length on screen is
measured on the instance that looks largest over the shutter. umbra pairs
every motion sample of every instance's transform with every position of
the camera. It takes the pair with the largest scale over distance:

- The scale is the most that the instance's transform stretches a length,
  in any direction.
- The distance is from the eye to the instance's bounds, no closer than the
  near plane.
- For an orthographic camera, the scale alone decides.
- Of pairs that are equal, umbra takes the closest one.

The other instances look smaller, and are finer than they need. The choice
is one for the whole mesh. So a single edge may still look longer than the
rate on another instance, for example when:

- a transform stretches one direction more than another;
- another instance brings a different part of the mesh close to the camera.

## When a mesh is refined again

A subdivided mesh is refined again when one of these changes:

- its topology, subdivision tags, points, primvars, sidedness or placement;
- its view: the settings' camera, its samples over the shutter, the images
  that see through it, or the dicing rate.

Each refinement commits the mesh with `kTopology`, `kPrimvars` and
`kMaterials`. It adds `kPlacement` when the mesh's placement changed too.

The render task chooses the view in its sync. Hydra runs that sync after
the cameras' and before the rprims'. When the view differs from the last
frame's, the delegate refines every subdivided mesh itself, in parallel. It
skips a mesh that Hydra is about to sync for a change that refines it
anyway. Hydra cannot be asked to sync the meshes. Under scene index
emulation, its change tracker takes no invalidation while it syncs. With
nothing moving, no mesh is refined again and nothing is committed.

## Considered options

- **Refining on the devices**, as patches that Embree and OptiX
  tessellate or intersect. Each device would need its own path for
  subdivision surfaces. The GPU's path would evaluate them in its hot path.
- **Refining once for the whole frame range**, at the camera's closest
  approach. A camera that dollies in would dice the first frames far
  finer than they need.
- **Refining at the first frame only.** A camera that dollies in would
  show the facets of the cage's refinement at the last frames.
- **Refining uniformly, to a fixed level.** The level that suits a close
  mesh wastes memory on a distant one. The reverse shows facets.
- **Measuring each instance apart**, and dicing a prototype per instance.
  Instances would no longer share their geometry
  (docs/adr/0012-umbra-is-a-hydra-renderer.md).

## Consequences

- A moving camera commits every subdivided mesh with `kTopology` at every
  frame. Devices then rebuild their acceleration structures.
- A mesh close to the camera can hold millions of triangles. Each edge is
  cut into 1024 segments at most.
- An instance that looks smaller than its mesh's largest one, such as a
  crowd's last instances, is diced finer than it needs.
