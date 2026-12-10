# A bridge makes a dependency ergonomic, and is not a gateway to it

This decision supersedes the section "Who calls what" of
docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md, under which code
outside `ext/` called the bridges and never a dependency's own API, save
three declared exceptions. It revises
docs/adr/0019-imath-is-the-math-framework.md, which declared Imath a fourth
exception to that rule. What a bridge holds, and the migration, stay as
ADR 0017 decided them; its table keeps the modules it drew, and the table
below lists the modules there are today.

Revised by docs/adr/0035-only-the-render-node-renders.md: the table below
lists the modules as they were when this decision was taken.
`coordinator` and `render` have been added since: `render` holds the
denoise, `Display` and what a render does with a frame once its passes are
rendered, which `delegate` no longer does; `remote` is a render node's
service of its coordinator, no longer a device of the coordinator's
render; and `resume`'s checkpoint is the coordinator's, which links no
Hydra, while `--overwrite` is gone
(docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
docs/architecture.md, *Level 1*, lists the modules there are today.

Revised by docs/adr/0063-points-vectors-and-transforms-carry-their-space.md:
Imath is a declared exception, for Imath alone, to direct calls: a module
names Imath only through `umbra::math`.

A bridge, `umbra::ext::<dep>` under `src/ext/<dep>`, is an extension point
over one dependency that makes it ergonomic to integrate into umbra: it
turns a call that throws into one that returns an explicit error, owns the
dependency's handles, and routes its diagnostics into umbra's log. It is
not the only way to the dependency. The rule of ADR 0017 did not describe
the code: the render delegate refines surfaces with OpenSubdiv and calls
OpenUSD beyond Hydra's base classes, the devices sample with OpenQMC, and
the CPU device and the delegate run on oneTBB, none of them through a
bridge and none of them declared. A list of exceptions that grows with
each library a module calls says nothing about what keeps umbra's code
sound. What does is that umbra's rules hold at every call.

## Who calls a dependency

1. Any module may call a dependency's API directly.
2. umbra's rules hold wherever the call is: no exception enters umbra's
   code, errors are `std::expected`, diagnostics go to umbra's log, and
   nothing allocates or locks on the hot path
   (docs/adr/0003-no-allocations-on-the-hot-path.md).
3. A bridge exists where keeping rule 2 takes work worth sharing: RAII
   owners of the dependency's handles; translation of its exceptions,
   errors and callbacks into `std::expected` and umbra's log;
   redeclarations of the functions the hot path calls, with their effects
   (`[[clang::nonblocking]]`); and conversions between its types and
   umbra's. A module uses a bridge when the bridge offers what it needs.

In practice a call that can throw is made through a bridge, or inside the
render delegate, which is built with exceptions and catches them at its
edge. A dependency that needs none of the work of rule 3, such as Imath,
OpenQMC or oneTBB, has no bridge, and the modules that use it call it.

The bridges and the render delegate are the only modules built with RTTI
and exceptions: the delegate because it derives from Hydra's classes, the
bridges so that they catch what their libraries throw. The compiler
rejects a `throw` or a `try` in any other module; review checks the rest
of rule 2 wherever a module calls a dependency.

## Modules

Each module's namespace follows its path.

| Path | Namespace | What it holds |
|---|---|---|
| `src/core` | `umbra::core` | the foundation: version and build information, errors, the log and progress, CPU topology, NUMA memory policy, floating-point configuration, and the handle owner, log hook and lazy format the bridges share |
| `src/cluster` | `umbra::cluster` | the transport between a coordinator and its workers: their connections, the framing of messages and the handshake, over TCP or in memory |
| `src/discovery` | `umbra::discovery` | how a coordinator and its workers find each other by mDNS |
| `src/delegate` | `umbra::delegate` | Hydra's render delegate: its prims, host copies, commit, render task, pass and buffers; the denoise, IES profiles and subdivision refinement; the API a render opens: `OpenSession`, `Session`, `Display` |
| `src/remote` | `umbra::remote` | a distributed render's two ends: the coordinator's workers as a device of its render, and a worker's service of its coordinator |
| `src/device` | `umbra::device` | the `Device` interface, the views of render data and change sets, the pass counter, the merge of films and the single-source code every device shares |
| `src/device/cpu` | `umbra::device::cpu` | the CPU device: its arenas, NUMA placement, BVHs and sample passes |
| `src/device/gpu` | `umbra::device::gpu` | the loader of the GPU module, linked into umbra, and the device it makes of each GPU, whose every call goes through the module |
| `src/device/gpu/backend` | `umbra::device::gpu::backend` | the GPU module, `libumbra-gpu.so`, loaded at run time: it describes the GPUs and renders on them over CUDA and OptiX, and links no umbra module |
| `src/movie` | `umbra::movie` | the encoding of a product's frames into an HDR10 AV1 movie |
| `src/resume` | `umbra::resume` | the run directory and the checkpoint file: whether a run continues or starts over, and which files `--overwrite` deletes |
| `src/ext/<dep>` | `umbra::ext::<dep>` | the bridge over `<dep>`, one each for OpenUSD (`usd`), OpenSubdiv, OpenVDB, Embree, CUDA, OptiX, OSL, OpenColorIO (`ocio`), OpenImageIO (`oiio`), Open Image Denoise (`oidn`), FFmpeg, nlohmann/json (`json`), mjansson/mdns (`mdns`) and libsodium (`sodium`), described in `src/ext/README.md` |

The devices depend on the interface, never the reverse.

## Considered options

- **Keeping the gateway, with a longer list of exceptions.** Each library
  a module calls directly would need an exception argued for it, and the
  list would record where calls go rather than whether umbra's rules hold
  at them.
- **A bridge over every dependency.** A bridge over Imath, OpenQMC or
  oneTBB would only pass calls through: they hold no handle a module must
  release by hand and report no error umbra must translate.

## Consequences

- Reading a bridge shows the work umbra does to make that dependency
  follow its rules. A dependency that needs none has no bridge.
- A module that calls a dependency directly keeps rule 2 itself, and
  review checks it there.
- Adding a call to a dependency from a module needs no decision, only that
  the call keeps rule 2.
