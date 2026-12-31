# Lights honor their linking, and prims choose the rays that see them

This decision supersedes docs/adr/0009-lights-light-everything.md. It
revises docs/adr/0012-umbra-is-a-hydra-renderer.md, under which lights
light everything.

It is revised by docs/adr/0087-lights-take-artistic-controls.md: umbra also
honors the artistic light controls that this decision leaves out. A light that
links its shadows is found by light sampling alone.

It is decided and not built. umbra still ignores both collections, with a
warning, as ADR 0009 did. Every ray sees every prim.

Under ADR 0009, every light illuminated every instance. Every instance cast
shadows from every light. `UsdLuxLightAPI` has two collections that say
otherwise, and ADR 0009 ignored them with a warning:

- `lightLink`, the prims a light illuminates;
- `shadowLink`, the prims that cast its shadows.

ADR 0009 took them for artistic controls with no physical counterpart.
umbra's aim of physical realism left them out.

That left umbra without what a renderer of shots needs to put CG into a
plate:

- A shadow catcher is a prim the camera does not see. It still receives
  the shadows of the CG.
- A holdout is a stand-in of something real. It cuts the CG behind it.
- A render layer shows the camera some of the prims. All of them still
  cast shadows and reflect.

Each needs a prim that some rays see and others do not. That is the same
departure from light transport as linking. Also, a stage lit with linking
for Karma, RenderMan or Arnold rendered differently in umbra. Light fell
where its artist had kept it out.

So umbra honors both:

- **Light and shadow linking.** A light illuminates only the prims of its
  `lightLink` collection. Only the prims of its `shadowLink` collection
  cast its shadows. The default collection, every prim, is the physical
  case and stays the cheap one.
- **Visibility per ray type.** A prim chooses which kinds of rays see it:
  camera rays, shadow rays, and the rays of the path's other bounces. The
  issue settles the attributes that say so, and their names (#584). USD has
  no standard schema for them.

The rest of umbra's physical realism stands. The artistic light controls
of docs/adr/0010-lights-are-physical.md stay ignored, with their warning.
Linking chooses which light reaches which prim. Visibility chooses which
ray meets which prim. What a light emits, and what a surface does with it,
stay physical.

## Consequences

- The render data holds, per instance, what linking and visibility need:
  - the light categories of each collection other than the default, which
    `hdsi`'s light linking scene index already gives;
  - a visibility mask per ray type.

  A light holds the categories it illuminates and shadows.
- The integrator tests a light's linking when it samples the light. Shadow
  rays and other rays filter out the hits that their ray type or the
  light's shadow linking excludes. A stage that links nothing pays for one
  test of a default it can skip.
- Embree and OptiX filter by per-instance masks, and OptiX's masks are 8
  bits. Visibility per ray type fits in them. Linking to more categories
  than the bits left needs a filter in the any-hit stage, which runs inside
  traversal. The integrator's issue measures that cost.
- The warning that lights link geometry goes, once linking renders.
- An image of a stage that authors linking or per-ray visibility is no
  longer a physically correct image. It is what the artist asked for.
- Visibility per ray type (#584) is the base for these features:
  - holdouts (#577);
  - render layers (#578);
  - the shadow catcher (#579);
  - clipping planes that cut more than camera rays (#603).
