# Opacity is decided in traversal by a presence program

Revised by docs/adr/0086-nothing-on-the-hot-path-waits.md. ADR 0003 has no
exception for texture misses any more. When a presence program misses a texture
tile, its ray is abandoned, and traced again once the texture tile is in memory.

It is decided and not built. Every surface is opaque to every ray.

Leaves, hair cards and fences are often flat cards. An opacity texture cuts
their shape out. Two inputs say where a ray passes through such a surface
as if it were not there (#593):

- `UsdPreviewSurface`'s `opacity` with `opacityThreshold`;
- OpenPBR's `geometry_opacity`.

In a cutout, the ray passes below the threshold. Where the opacity is
partial, the ray passes with a probability of one minus the opacity.
Without these inputs, a tree of cards renders as a stack of rectangles.

The renderer has to decide whether a ray passes through a hit while the ray
traverses the scene. That happens in the any-hit stage of Embree and OptiX.
Decided after traversal, every card a ray passes through would cost a new
ray. A tree has tens of layers. This meets three of umbra's decisions:

- Opacity comes from the material's network. The network shades in OSL in
  its own stage of the wavefront path tracer, in batches on the CPU
  (docs/adr/0013-devices-render-from-their-own-memory.md). It does not
  shade one point at a time inside traversal.
- A texture read on the CPU goes through OpenImageIO's cache. That cache is
  docs/adr/0003-no-allocations-on-the-hot-path.md's exception.
- A partial opacity is a random choice. Suppose each thread drew it from a
  stream of its own. A camera ray could then pass through a leaf that the
  shadow ray of the same sample hits. Two runs would choose differently.

## The decision

- **A presence program per material.** At the commit, the host compiles
  the part of a material's network that computes its opacity into a
  program of its own:
  - on the CPU, an OSL shader group executed one point at a time;
  - on the GPU, a callable program that the any-hit stage calls.

  A material whose opacity is 1 has no presence program. Its prims are
  opaque to traversal at no cost.
- **Constants and single textures skip the program.** The any-hit stage
  reads directly an opacity that is a constant, or one texture lookup.
- **The random choice is a hash.** A hash decides partial opacity. It
  hashes the sample, its pixel and pass, and the instance and primitive
  hit. Every ray of a sample, camera, shadow or bounce, makes the same
  choice at the same surface. Every run makes the same one.
- **One any-hit stage.** Two tests run in the same any-hit stage, the
  cheaper first:
  - the presence test;
  - the linking and visibility filter of
    docs/adr/0041-lights-link-and-prims-choose-their-rays.md.

## Consequences

- OSL runs in traversal as well as in shading. A CPU thread holds a
  shading context for its presence programs, allocated before the hot path.
  A GPU module links the presence callables.
- ADR 0003's exception covers a texture miss in a presence program on the
  CPU. The exception now applies inside traversal too.
- Instances whose material has a presence program lose OptiX's and
  Embree's opaque fast path. The rest keep it.
- A choice keyed on the primitive makes a partly opaque surface present or
  absent as a whole for one sample. Two surfaces with the same partial
  opacity are not correlated, since their primitives differ.
- #593 settles which opacity inputs are read (UsdPreviewSurface, OpenPBR,
  MaterialX `surface` opacity), and the hash.
