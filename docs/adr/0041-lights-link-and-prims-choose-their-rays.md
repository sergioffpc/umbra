# Lights honor their linking, and prims choose the rays that see them

This decision supersedes docs/adr/0009-lights-light-everything.md. It
revises docs/adr/0012-umbra-is-a-hydra-renderer.md, under which lights
light everything.

It is decided and not built: umbra still ignores both collections, with a
warning, as ADR 0009 did, and every ray sees every prim.

ADR 0009 had every light illuminate every instance and every instance cast
shadows from every light, and ignored, with a warning, the two collections
of `UsdLuxLightAPI` that say otherwise: `lightLink`, the prims a light
illuminates, and `shadowLink`, the prims that cast its shadows. It took
them for artistic controls with no physical counterpart, which umbra's aim
of physical realism left out.

That left umbra without what a renderer of shots needs to put CG into a
plate. A shadow catcher is a prim the camera does not see that still
receives the shadows of the CG; a holdout is a stand-in of something real
that cuts the CG behind it; a render layer shows the camera some of the
prims while all of them still cast shadows and reflect. Each needs a prim
that some rays see and others do not, which is the same departure from
light transport as linking. And a stage lit with linking for Karma,
RenderMan or Arnold rendered differently in umbra, with light where its
artist had kept it out.

So umbra honors both:

- **Light and shadow linking.** A light illuminates only the prims of its
  `lightLink` collection, and only the prims of its `shadowLink` collection
  cast its shadows. The default collection, every prim, is the physical
  case and stays the cheap one.
- **Visibility per ray type.** A prim chooses which kinds of rays see it:
  camera rays, shadow rays, and the rays of the path's other bounces. The
  attributes that say so, and their names, are the issue's to settle
  (#584): USD has no standard schema for them.

The rest of umbra's physical realism stands: the artistic light controls
of docs/adr/0010-lights-are-physical.md stay ignored, with their warning.
Linking and visibility choose which light reaches which prim, and which
ray meets which prim; what a light emits and what a surface does with it
stay physical.

## Consequences

- The render data holds, per instance, what linking and visibility need: the
  light categories that `hdsi`'s light linking scene index already gives
  each collection other than the default, and a visibility mask per ray
  type. A light holds the categories it illuminates and shadows.
- The integrator tests a light's linking when it samples the light, and
  shadow rays and other rays filter the hits their ray type or the light's
  shadow linking excludes. A stage that links nothing pays for one test of
  a default it can skip.
- Embree and OptiX filter by per-instance masks, and OptiX's masks are 8
  bits. Visibility per ray type fits in them; linking to more categories
  than the bits left needs a filter in the any-hit stage, which runs inside
  traversal. The integrator's issue measures that cost.
- The warning that lights link geometry goes, once linking renders.
- An image of a stage that authors linking or per-ray visibility is no
  longer a physically correct image: it is what the artist asked for.
- Holdouts (#577), render layers (#578), the shadow catcher (#579) and
  clipping planes that cut more than camera rays (#603) build on
  visibility per ray type (#584).
