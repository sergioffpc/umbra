# Single-source rendering code lives apart from the devices

Revised by docs/adr/0075-modules-are-grouped-by-component.md, in its names and its order.
`sampling` is `sampler` and `density`, and `film` is `pixel`. The module
`device` divides, and the order is `base ← contract ← render/backend ←
device`. The rendering code stays apart from the devices.

Revised by docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md.
Under that revision, the rendering modules hold the math of a path. Each
backend holds the trace of its rays, and how its paths are laid out, queued
and scheduled. The path queues find their home in the backend, not in a
rendering module.

`device` held two kinds of code:

- What every device runs on: the render data and change sets the delegate
  hands it, the `Device` interface and the pass counter. The film's layout
  and its hand-off to the host are of this kind too.
- What every device renders with: the sampler, the camera rays, the pixel
  filter, the film's accumulation, the light shapes, the base color of a
  material and the placeholder integrator.

The second kind is the single-source code of
docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md. It is
written once for clang and nvcc. It is where the path tracer, its BSDFs and
its light sampling will grow.

With both kinds in one module, nothing held their direction:

- `film.h` held the film's layout, which the host's merge, the render node
  and the coordinator read. It also held the placeholder integrator. So the
  coordinator, which has no devices, included the sampler and the light
  shapes through it.
- The sampler included the camera, for the samples of a camera ray.
- The id table, which is infrastructure, included the camera rays.

A reader looking for the light transport found it inside the film.

## The decision

- **Six modules hold the single-source rendering code.** Each has its own
  directory, namespace and CMake target. So a module sees only the headers
  of those it depends on, and the compiler holds the direction:
  - `sampling`: the sampler, its cache and its sample domains;
  - `camera`: the camera model and the rays it casts;
  - `film`: the pixel filter and the accumulation of a pixel's samples into
    a device's film;
  - `light`: the shapes of the lights rays meet, and the sampling of their
    points;
  - `material`: what the devices make of a material network, today its base
    color and the fallback material's BSDF;
  - `integrator`: the light transport, today direct light and the GPU's
    placeholder. It also holds the first stage of a path, the samples of its
    camera ray, where the sampler, the pixel filter and the camera meet.
- **They lie between `device` and the devices' backends**:
  `core, math ← device ← sampling, camera, film, light, material ←
  integrator ← device/cpu, device/gpu`. `sampling` depends on `core` alone.
  `ext::embree` depends on `light`, and registers its shapes as Embree's user
  geometry.
- **`device` keeps what every device runs on**:
  - the render data and change sets;
  - the `Device` interface and the frame parameters;
  - the pass counter and the passes of a product;
  - the film's layout and its running mean (`film_layout.h`);
  - the hand-off and merge of the films.

  The film's layout stays because the host, the render node and the
  coordinator read it. Only a device accumulates into it. `device` depends
  on no rendering module. `render`, the coordinator and `math` reach none
  (`forge lint --only modules`).
- **The trace of a ray stays in each backend**, as ADR 0011 decides: Embree's
  on a CPU and OptiX's on a GPU. The integrator is a template over the trace.
  So the rest of a path is the same code on both. No virtual call,
  allocation or indirection enters the hot path. The moves change where code
  lives, not what it compiles to.
- **A module is born when its code is.** BSDFs, BSSRDFs, path queues, direct
  lighting and multiple importance sampling find their module here when they
  are written (#102, #103), not before.

## Considered options

- **Keep the code in `device`, in subdirectories.** It costs the least to
  move. But every directory would see every other, as before. The direction
  would be a convention again.
- **One module, a kernel, with the concepts in subdirectories.** Cycles's
  `kernel/` holds its camera, film, integrator and closures this way. It has
  fewer targets. But it has the same visibility between concepts as
  subdirectories of `device`.
- **The film and the pixel filter in `render`.** `render` lies above
  `device`, and links Open Image Denoise, OpenImageIO and OpenColorIO. The
  devices, the GPU module's kernels among them, would depend on `render`.
  And `render` depending on `device` would close a cycle.
- **The render data in a module of its own, under everything**, as Cycles's
  `scene/`. It would free `device` of the delegate's contract. But it moves
  types that some eighty files outside `device` name. And no dependency this
  decision needs calls for it: the rendering modules depend on `device` for
  the render data, and nothing of `device` depends on them.

## Consequences

- A rendering algorithm has one home, and its module says what it may use.
  `sampling` cannot reach the camera. Nothing below `integrator` can reach
  the light transport.
- The coordinator, `render`, `remote` and `resume` no longer include the
  sampler, the camera rays or the integrator.
- Six small modules each carry a README, a test target (`tests/<module>/`)
  and an entry in CLAUDE.md's ADRs by module.
- The GPU module builds `src/camera/camera_rays.cc` and
  `src/material/base_color.cc` in, as it built them from `src/device/`.
  `src/integrator/single_source_check.cu` keeps every rendering module's
  single-source code compiling under nvcc.
