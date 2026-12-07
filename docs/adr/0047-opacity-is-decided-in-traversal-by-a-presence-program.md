# Opacity is decided in traversal by a presence program

It is decided and not built: every surface is opaque to every ray.

Leaves, hair cards and fences are often flat cards with an opacity texture
that cuts their shape out. `UsdPreviewSurface`'s `opacity` with
`opacityThreshold`, and OpenPBR's `geometry_opacity`, say where a ray
passes through such a surface as if it were not there: below the threshold
in a cutout, and with a probability of one minus the opacity where it is
partial (#593). Without them, a tree of cards renders as a stack of
rectangles.

Whether a ray passes through a hit has to be decided while the ray
traverses the scene, in the any-hit stage of Embree and OptiX. Decided
after traversal, every card a ray passes through would cost a new ray, and
a tree has tens of layers. That meets three of umbra's decisions:

- Opacity comes from the material's network, which shades in OSL in its
  own stage of the wavefront path tracer, in batches on the CPU
  (docs/adr/0013-devices-render-from-their-own-memory.md), not one point
  at a time inside traversal.
- A texture read on the CPU goes through OpenImageIO's cache, which is
  docs/adr/0003-no-allocations-on-the-hot-path.md's exception.
- A partial opacity is a random choice. If each thread drew it from a
  stream of its own, a camera ray could pass through a leaf that the
  shadow ray of the same sample hits, and two runs would choose
  differently.

## The decision

- **A presence program per material.** At the commit, the host compiles
  the part of a material's network that computes its opacity into a
  program of its own: on the CPU an OSL shader group executed one point at
  a time, on the GPU a callable program the any-hit stage calls. A
  material whose opacity is 1 has none, and its prims are opaque to
  traversal at no cost.
- **Constants and single textures skip the program.** An opacity that is a
  constant, or one texture lookup, is read directly in the any-hit stage.
- **The random choice is a hash.** Partial opacity is decided by a hash of
  the sample, its pixel and pass, and of the instance and primitive hit.
  Every ray of a sample, camera, shadow or bounce, makes the same choice
  at the same surface, and every run makes the same one.
- **One any-hit stage.** The presence test and the linking and visibility
  filter of docs/adr/0041-lights-link-and-prims-choose-their-rays.md run
  in the same any-hit stage, the cheaper test first.

## Consequences

- OSL runs in traversal as well as in shading: a CPU thread holds a
  shading context for its presence programs, allocated before the hot path,
  and a GPU module links the presence callables.
- A texture miss in a presence program on the CPU is covered by ADR 0003's
  exception, now inside traversal too.
- Instances whose material has a presence program lose OptiX's and
  Embree's opaque fast path; the rest keep it.
- A choice keyed on the primitive makes a partly opaque surface present or
  absent as a whole for one sample. Two surfaces with the same partial
  opacity are not correlated, since their primitives differ.
- Which opacity inputs are read (UsdPreviewSurface, OpenPBR, MaterialX
  `surface` opacity), and the hash, are #593's to settle.
