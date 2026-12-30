# pipeline

The `pipeline` module takes the devices of a render node through the frames of a
run. It holds three things that every device needs, whatever its kind:

- the interface that a device implements;
- the frame pipeline, which has every device commit and render each frame;
- the choice of a run's devices: what `--devices` asks for, and which devices
  of a machine that is.

## Devices

A device is a part of the machine that renders: the cores of one NUMA node, or
one GPU. Each device holds its own copy of the scene in its own memory, and
reads nothing else while it renders
(`docs/adr/0013-devices-render-from-their-own-memory.md`).

The devices implement the interface in modules of their own. Each depends on
`pipeline`, never the reverse:

- the CPU device is `umbra::device::cpu` (`src/device/cpu/`);
- the GPU device is `umbra::device::gpu` (`src/device/gpu/`).

The rendering algorithms are not here either. Both kinds of device run the same
ones, the modules of `src/render/backend/`
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
`pipeline` depends on one of them only, `guiding`, for the type of the guiding
field that a device takes for a frame.

## A frame, step by step

Before the first frame, the render node asks each device to make its programs
ready (`Device::CompilePrograms`). A GPU compiles them, unless OptiX's cache
holds them, and says how long it took. A CPU has nothing to compile. So no
frame waits for a compile.

1. The session adds the frame (`FramePipeline::Add`).
2. Each device commits the frame's change set into its own memory. All the
   devices do so at once, each on a host thread of its own. Then each takes
   the frame's guiding field, or none (`ProductEvents::Guide`,
   `Device::Guide`). The host does not wait for it, and syncs the next frame
   meanwhile. By default a device gets no field, and the render frontend hands
   none over, so every frame renders unguided.
3. Each device renders the frame's render products in order. The devices share
   the passes of a product. A device that finds no pass left goes on to the next
   product at once, while others still finish the one before.
4. Passes of a product may come back, when another render node is lost. A device
   goes back to render them.
5. The session finishes the products in order, each once every device has left
   it (`FramePipeline::Finish`). Then it adds the next frame
   (`docs/adr/0036-frames-render-one-after-another.md`).

A device that fails halts the render. In two cases it sits out the rest of the
run instead, and the others render on: when it runs out of memory at a commit,
and when it is a GPU that fails as it renders, and its passes can go to another
device. `frame_render.h` draws the products over time, and gives the exact
conditions.

## The module

`session`, of the render frontend, runs a render node's devices through the
frame pipeline (`src/render/frontend/session/render_task.h`). The module
depends on these modules:

- `prim`, for the change set a device commits;
- `product`, for the frame parameters of each render product;
- `pass`, for the counter a device takes its zones of image tiles from;
- `film`, for the host film a device hands its device film to;
- `guiding`, for the guiding field a device takes for a frame;
- `metric`, for the kinds of device and the figures of a commit;
- `core`, `diagnostic`, `identity`, `machine`, `quantity` and `thread`.

Public headers (`include/umbra/device/pipeline/`):

- `device.h`: the `Device` interface. This file owns what a device is, and why
  each has a copy of the scene. `Device::Commit` updates the device's copy, and
  `Device::Render` renders a render product from it. `Device::CanSitOut` says
  whether the device may sit out when it fails as it renders: a GPU may, and a
  CPU device may not. `Device::last_commit` gives the figures that the device
  counted of its last commit, and `Device::live` what it says of itself now.
  `Device::Guide` hands the device the frame's guiding field, and
  `Device::Learn` traces a pass of a learning phase's small image.
  `Device::EstimateMemory` says what a frame would take of the device's
  memory, without a commit.
- `device_choice.h`: which devices of a machine a render runs on. This file
  owns the values of `--devices`. `ParseDevices`
  reads a value, and `ResolveDevices` finds its devices among those that a
  machine offers (`MachineDevices`). It creates no device.
- `device_threads.h`: `OnEachDevice`, which runs one piece of work on every
  device at the same time, each on a host thread of its own. Once every device
  is done, it reports the first failure in the devices' order.
- `memory_estimate.h`: `MemoryEstimate`, what a frame would take of a
  device's memory: a range of bytes for each prim and kind, the bytes of no
  prim, and the device's capacity. This file owns the memory estimate.
  `ListPrims` lists the prims of a whole change set, each with the prims that
  use it, and the devices fill in the bytes. The range of bytes is
  `include/umbra/contract/metric/byte_range.h`.
- `memory_tree.h`: `MemoryTree`, an estimate laid out as a tree of the stage's
  prims, each node with the bytes of its subtree. This file owns the memory
  tree. `BuildMemoryTree` places each prim by its path, an item that prims
  share at the nearest common ancestor of its users, and a prototype at that
  of its instances, which `Places` sums up. `CutForDisplay` folds the small
  children of each node into one, and `NameOf` and `NoteOf` give a node's
  name and what it is shared by.
- `memory_check.h`: the memory verdict of each device, and the text of
  `umbra check`. This file owns the memory verdict. `Judge` compares a range
  with a capacity, `MergeFrames` keeps each node's largest range over the
  frames, `GroupDevices` groups the devices of one kind, capacity and
  estimate, and `CheckText` writes each group's line, and its tree when it
  may not fit.
- `frame_render.h`: `FramePipeline`, which renders the frames on every device.
  This file owns the frame pipeline, and what it is for a device to sit out.
  `ProductRender` is what the devices read and write of one product.
  `ProductEvents` is what the caller implements, to commit a frame, to hand
  each device the frame's guiding field, and to hear how its products go. While the pipeline lives, the process's wait sampler
  samples at the render's pace (`include/umbra/base/machine/wait_sampler.h`).

Private headers (`src/device/pipeline/`):

- `frame_schedule.h`: `FrameSchedule`, which knows where the devices are in one
  frame's products. The frame pipeline makes one per frame it adds.

The tests are in `tests/device/pipeline/`, and the benchmarks in
`bench/device/pipeline/`.
