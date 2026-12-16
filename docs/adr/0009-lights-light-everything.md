# Every light lights everything: no light or shadow linking

This decision is superseded by
docs/adr/0041-lights-link-and-prims-choose-their-rays.md: lights honor
their linking, and prims choose the rays that see them.

USD lets a light restrict what it affects with two collections of
`UsdLuxLightAPI`:

- `lightLink`, the prims the light illuminates;
- `shadowLink`, the prims that cast its shadows.

Both are artistic controls with no physical counterpart. In the physical
world, no light skips a surface. No surface lets one light through while it
blocks another.

umbra aims to render as physically as it can, so it does not honor them.
Every light illuminates every instance, and every instance casts shadows from
every light. The Scene holds no linking: instances carry no light or shadow
mask, and lights carry no category.

A stage that authors linking is still rendered, and the difference is not
silent. At the end of `Syncing scene`, one warning reports the lights whose
`lightLink` or `shadowLink` is not the default collection of every prim. The
warning gives their count and the first of them. `hdsi`'s light linking
scene index stays in the Hydra chain to tell those collections apart. It
gives the default collection no category, and any other collection a
category of its own.

## Consequences

- The integrator tests no light mask, and shadow rays filter no hit. The
  BVHs, Embree's and OptiX's, need no per-instance mask for linking.
- A stage lit with linking for another renderer (Karma, RenderMan, Arnold)
  renders differently in umbra. Lights reach what the artist excluded, and
  shadows fall where the artist removed them.
