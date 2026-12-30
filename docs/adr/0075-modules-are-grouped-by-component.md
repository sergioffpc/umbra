# Modules are grouped by component, with one responsibility each

Revised by docs/adr/0105-the-contract-group-is-named-shared.md, in one name.
The group `contract` is `shared`: its directories, its namespace and its
targets. Its modules, its layer and what it holds stay as decided here.

This decision revises four records, in the names they use and in one order:

- docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md,
  in its list of modules and in its order. `sampling` is now `sampler` and
  `density`, and `film` is `pixel`. The module `device` divides into `prim`,
  `validation`, `memory` and `pipeline`. Its render data, as `prim`, and its
  film layout, pass counter and frame parameters go to `contract`. Its
  order, `core, math ← device ← the rendering modules ← device/cpu,
  device/gpu`, becomes `base ← contract ← render/backend ← device`. The
  decision itself stands: the rendering code stays apart from the devices.
- docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md and
  docs/adr/0032-a-bridge-is-not-a-gateway.md, by name. `src/ext/<dep>` and
  `umbra::ext::<dep>` become `src/base/bridge/<dep>` and
  `umbra::base::bridge::<dep>`. What a bridge holds, and who may call a
  dependency, do not change.
- docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md, which
  names `core` for what `diagnostic` now holds.

The other records name modules and paths as they were when each was
written, and stay as they are.

`src/` listed 19 directories side by side, 21 modules with `device/cpu` and
`device/gpu`. The tree did not say which process a module runs in, nor which
modules both processes share. `docs/architecture.md` said it in prose.

Eight modules held more than one responsibility: `render`, `device`,
`delegate`, `remote`, `core`, `resume`, `coordinator` and `sampling`. Their
`#include`s showed it. The render delegate included `render` 33 times, 22 of
them for the frame statistics and none for the denoise or a product's file.
The coordinator and the protocol, which have no devices, read the film's
layout and the pass counter out of `device`. The single-source modules and
`math` included five headers of `core`, and nothing else of it.

## The decision

- **A directory of `src/` is a group of modules.** A group holds the modules
  of one component. `movie` is a module of its own, in no group.

  | Group | Holds | Modules |
  | --- | --- | --- |
  | `network` | what joins a coordinator node and its render nodes | `protocol`, `service`, `transport`, `discovery` |
  | `render/frontend` | the stage, through Hydra, into each device's change set | `delegate`, `subdivision`, `ies`, `scene`, `commit`, `session` |
  | `render/backend` | the single-source rendering code | `sampler`, `density`, `spectrum`, `camera`, `pixel`, `light`, `material`, `integrator` |
  | `device` | what a device holds and runs | `validation`, `memory`, `pipeline`, `cpu`, `gpu` |
  | `coordinator` | a run, from its passes to its files | `run`, `checkpoint`, `directory`, `image` |
  | `contract` | what umbra's parts agree on | `product`, `film`, `pass`, `metric`, `stage_identity`, `stage_digest`, `prim` |
  | `base` | what every module stands on | `core`, `quantity`, `identity`, `diagnostic`, `machine`, `thread`, `math`, `colorimetry`, `bridge` |

  A render node runs `network`, `render` and `device`. The coordinator node
  runs `network` and `coordinator`. Both run `contract` and `base`.
  `include/umbra/`, `tests/` and `benchmarks/` mirror the tree. `apps/` stays
  as it is.
- **A module holds one responsibility.** Its README says it in one
  paragraph. A file that keeps a module from one responsibility moves, or
  divides.
- **`contract` holds two kinds of agreement.** The two processes agree on
  `product`, `film`, `pass`, `metric` and `stage_identity`. Inside a render
  node, the render frontend, the render backend and the devices agree on
  `prim`: the render data and the change sets.
- **`base` stands on nothing of umbra.** Its bridges depend on modules of
  `base` alone. The Embree bridge converts no ray of a light shape: the CPU
  device does, which alone calls those conversions.
- **The groups are layers.** A group includes only the groups under it:

  ```text
  render/frontend
  device               coordinator
  render/backend       network
  contract
  base
  ```

  `render/frontend` stands on `device`, and `device` on `render/backend`.
  `coordinator` stands on `network`. All stand on `contract` and `base`.
  `network` and `coordinator` include nothing of `render` or `device`, as
  docs/adr/0035-only-the-render-node-renders.md asks of a coordinator node
  with no devices. `movie` stands on `base` alone.
- **`python3 -m forge lint --only modules` is the proof**, on the CMake
  targets. `forge/modules.py` holds the order of the groups (`BELOW`) and
  the rules that keep targets apart (`APART`). A rule that names no target
  of the graph fails the lint, since it holds of nothing.
- **A module's directory, namespace and target are one name**:
  `src/render/backend/sampler`, `umbra::render::backend::sampler` and
  `umbra_render_backend_sampler`. A header is included by its path,
  `umbra/render/backend/sampler/sampler.h`. A bridge is
  `umbra::base::bridge::<dep>`. `checks/namespace.py` holds the rule.
- **A qualifier starts at the innermost namespace that the code and the
  name share.** Code of `base` writes `core::Error`, and code outside `base`
  writes `base::core::Error`. The namespaces nested in `umbra::delegate` for
  its private code are gone: each module is its own namespace.
- **A module's name is a singular noun, written out.** `cpu`, `gpu`, `ies`
  and `math` stay, as the words people use.
- **Backend names two things, and the documents say which.** The render
  backend is the group `render/backend`. A device backend is the code of one
  kind of device, the module `cpu` or `gpu`.
- **`scene` is the module of the host copies**: what the stage becomes on
  the host. `GLOSSARY.md` still avoids scene for render data.
- **The process is the coordinator node**, as the other is the render node.
  Coordinator alone names the group and its namespace.

Five places of the code changed with the tree, and none changed a result:

1. `ies` holds the whole LM-63 format, and returns a type of its own. The
   delegate reads the file through OpenUSD, and fills the host copy from
   that type.
2. `FilmValue` lies beside the render var, in `product`. `ShowPlane` lies in
   `image`.
3. `DeviceKind` and its names lie in `metric`. The class `Device` stays in
   `pipeline`.
4. `ShapeRayOf` and `HitOf` lie in `cpu`, out of the Embree bridge.
5. `FrameCameraModel` lies in `memory`, beside the id table.
   `MakeCameraModel` stays in `camera`.

Three more followed from the targets. `CopyRequest` and `FilmSchedule` lie
in `product` (`film_schedule.h`), so `film` and `product` declare nothing of
each other ahead. `Primvar::Count` is inline in `prim`. The 31 private
headers of the old delegate that its new neighbours include are public
headers of their modules.

## Considered options

- **Keep 19 directories, and say the groups in the architecture document.**
  It costs nothing. But the document and the tree then say two things, and
  no tool checks the order of the groups.
- **Group the directories, and keep the old namespaces and targets.** Fewer
  lines change. But a file's path, namespace and target then differ, and
  `checks/namespace.py` has no rule to hold.
- **One group, `shared`, for `contract` and `base`.** Both lie under every
  other group. But `base` knows nothing of rendering, and `contract` is what
  rendering's parts agree on. A change to `contract` is a change to an
  agreement, and a reader should see that from the path.
- **`ies` without OpenUSD's parser.** `ies` compiles pxrIES into itself and
  catches what it throws, so it is built with exceptions. Writing a parser
  of umbra's own is not this decision.
- **Namespace aliases in place of the long qualifiers.** A qualifier such as
  `base::math::Vectorf<base::math::Light>` is long. An alias local to a
  function or to a file's internal namespace shortens it where a file needs
  it, as `light_shapes.h` does. A project-wide alias would hide the group.

## Consequences

- The tree says which process runs a module, and what both processes
  share.
- 42 modules have 42 READMEs, each with one responsibility. `CLAUDE.md`
  indexes the ADRs by these modules.
- A qualifier from another group is longer than before.
- The exceptions and RTTI of the render frontend are those of four modules:
  `delegate`, `ies`, `commit` and `session`. `scene` and `subdivision` are
  built without them.
- The benchmark executables are named by their module's path. `forge bench
  --compare` pairs results by executable, so results from before this
  decision pair with none after it.
- The log's components keep their names (`core`, `device`, `cluster`): a
  user's `--log` options do not change.
