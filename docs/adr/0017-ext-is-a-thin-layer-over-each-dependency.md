# ext/ is a thin layer over each dependency

Revised by docs/adr/0032-a-bridge-is-not-a-gateway.md. Its section "Who
calls what" is superseded, since any module may call a dependency directly.
ADR 0032 lists the modules there are today. The table below keeps the
modules this decision drew.

Revised by docs/adr/0075-modules-are-grouped-by-component.md, by name. A bridge
is `umbra::base::bridge::<dep>` under `src/base/bridge/<dep>`. What a bridge
holds does not change.

Revised by #657. The errors of the GPU module and of the CUDA and OptiX
bridges stay messages. But out of memory is told apart. A device that runs
out of memory at its commit sits out the rest of the run
(docs/adr/0036-frames-render-one-after-another.md). Any other failure
stops the run. Out of memory crosses in three steps:

1. Each of the two bridges says whether a message of its own is out of
   memory (`IsOutOfMemory`). It tells by the error's name it wrote into
   the message.
2. The module's status carries it across the ABI as an outcome of its own,
   `ModuleOutcome::kOutOfMemory`.
3. The loader turns that outcome into `kResourceExhausted`.

The Embree bridge turns `RTC_ERROR_OUT_OF_MEMORY` into
`kResourceExhausted`.

`src/ext/` holds umbra's bridges to third-party libraries. Over time they
also took in umbra's own logic. The render delegate grew inside the OpenUSD
bridge, the CPU device inside the Embree bridge, and the denoise inside the
OIDN bridge. This decision draws the line again. A bridge makes one
dependency follow umbra's rules and holds nothing else. umbra's logic lives
in modules of its own: the render delegate, and the devices behind their
interface.

## What a bridge holds

`src/ext/<dep>`, the module `umbra::ext::<dep>`, makes one dependency follow
the project's rules: no exceptions, errors as `std::expected`, diagnostics
in umbra's log, and no allocation or lock on the hot path. It holds only:

- RAII owners of the dependency's handles;
- translation of the dependency's errors, exceptions and callbacks into
  `core::Error` (messages, for the bridges linked into the GPU module),
  `std::expected` and umbra's log;
- redeclarations, with their effects (`[[clang::nonblocking]]`), of the
  dependency's functions that the hot path calls;
- conversions between the dependency's types and umbra's plain types.

The CUDA and OptiX bridges are linked into the GPU module, a shared
library that links no umbra module. Their errors are messages, as the
module's are, and they log through the function the module hands them.
The CUDA bridge is a layer over the CUDA runtime API, linked statically.
The GPU's host code has always called that API. The runtime loads the
driver. Moving to the driver API would change behavior for nothing the
bridge needs.

A bridge decides nothing about how umbra renders. It has no algorithm, no
policy and no choice of device. Code that decides lives in the module that
uses the bridge.

## Who calls what

Code outside `ext/` calls the bridges, never a dependency's own API. Every
module calls Imath, umbra's math framework, directly
(`0019-imath-is-the-math-framework.md`). Three exceptions are declared
here:

- **The render delegate may include Hydra's headers.** It derives from
  Hydra's base classes (`HdRenderDelegate`, its prims, `HdRenderPass`,
  `HdRenderBuffer`) and reads the scene delegate through them. Hydra does
  not throw through these calls. Anything that can fail on OpenUSD's side
  goes through the OpenUSD bridge: initialization, plugins, opening the
  stage, and Tf's diagnostics.
- **The CPU device may call Embree's API.** It builds its BVHs and traces
  its rays through Embree's C API. That API neither throws nor allocates on
  the hot path. So wrapping each call would add nothing but a layer to
  pass through. The CPU device holds Embree's handles through the bridge's
  owners. It reports its errors through the bridge's translation. On the
  hot path, it calls only the functions the bridge redeclares nonblocking.
- **The GPU device's programs may call OptiX's device intrinsics**
  (`optixTrace`, `optixGetPayload_*` and the like). They neither throw nor
  allocate. Wrapping each of them would add nothing but a layer to pass
  through. The GPU's host code calls CUDA and OptiX through their
  bridges.

The rule holds by convention. CONTRIBUTING.md states it, and review checks
it. No tool enforces it. Every dependency installs under one prefix. So the
build cannot hide one library's headers from a module that is not its
bridge.

## Modules

Each module's namespace follows its path.

| Path | Namespace | What it holds |
|---|---|---|
| `src/delegate` | `umbra::delegate` | Hydra's render delegate: its prims, host copies, commit, render task, pass and buffers; the denoise, IES profiles and subdivision refinement; the API a render opens: `OpenSession`, `Session`, `Display` |
| `src/device` | `umbra::device` | the `Device` interface, the pass counter, the frame parameters, the merge of films and the single-source code |
| `src/device/cpu` | `umbra::device::cpu` | the CPU device: its arenas, NUMA placement, BVHs and sample passes |
| `src/device/gpu` | `umbra::device::gpu` | the GPU device and the OptiX module it loads at run time |
| `src/ext/<dep>` | `umbra::ext::<dep>` | the bridge over `<dep>` |

The devices depend on the interface, never the reverse. The render
delegate is built as the bridges are, with RTTI and exceptions, because it
derives from Hydra's classes. It catches every exception at its edge, as a
bridge does, and exposes only umbra's types.

## Migration

The modules move one boundary at a time. Each move is mostly a move of
files, with no change of behavior, so that review sees only the move.
They go in this order:

1. the render delegate, out of the OpenUSD bridge;
2. the CPU device, out of the Embree bridge;
3. the GPU device, over new CUDA and OptiX bridges;
4. the denoise, out of the OIDN bridge and into the delegate.

## Considered options

- **The delegate in `ext/usd`, as an exception to the rule.** It is most of
  the code under `ext/`, and all of it is umbra's logic. The rule would
  then describe almost nothing.
- **A scene module with no OpenUSD types, behind a minimal Hydra layer.**
  It would move the sync out of Hydra's prims, which is where Hydra hands
  over what changed. That is much work, and no device or test needs it.
- **Wrapping Hydra's base classes, Embree's API and OptiX's intrinsics in
  the bridges.** The wrappers would only pass calls through, in hot code on
  both the CPU's side and the GPU's.
- **Enforcing the include rule with a check, or with one install prefix per
  dependency.** Review is enough for a rule this small. A separate prefix
  per dependency would mean changing the deps layer and every
  `find_package`.
- **One migration in one change.** It would be faster but hard to review.
  It would also conflict with every change in flight.

## Consequences

- Reading a bridge shows what umbra demands of that dependency, and
  nothing about how umbra renders.
- umbra's logic lives where its concept lives. The denoise and the
  subdivision refinement are steps of the delegate's work, and the BVH is
  the CPU device's.
- The render delegate is a second module built with RTTI and exceptions,
  besides the bridges.
- Nothing stops a module from including a dependency's headers but review.
