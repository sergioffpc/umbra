# pipeline

The `pipeline` module holds what every device runs through. It holds the
interface every device implements, and the frame pipeline that takes a
render node's devices through each frame
(`docs/adr/0013-devices-render-from-their-own-memory.md`,
`docs/adr/0036-frames-render-one-after-another.md`).

The devices implement the interface in modules of their own. Each depends on
`pipeline`, never the reverse:

- the CPU device is `umbra::device::cpu` (`src/device/cpu/`);
- the GPU device is `umbra::device::gpu` (`src/device/gpu/`).

The module holds what every device runs on, not what a device renders. The
rendering algorithms that both kinds of device run are single-source. They
are the render backend, the modules of `src/render/backend/`
(`docs/adr/0066-single-source-rendering-code-lives-apart-from-the-devices.md`).
The module depends on none of them.

`session`, of the render frontend, runs a render node's devices through the
frame pipeline (`src/render/frontend/session/render_task.h`). The module
depends on these modules:

- `prim`, for the change set a device commits;
- `product`, for the frame parameters of each render product;
- `pass`, for the counter a device takes its sample passes from;
- `film`, for the host film a device hands its device film to;
- `metric`, for the kinds of device and the figures of a commit;
- `core`, `diagnostic`, `machine` and `thread`.

Public headers (`include/umbra/device/pipeline/`):

- `device.h`: the `Device` interface. A device commits a change set into its
  own memory, and renders a render product from it. A commit that runs out
  of memory fails with `kResourceExhausted`. The device then sits out the
  rest of the run. A device that fails as it renders tells its counter the
  passes it lost. A GPU can sit the rest of the run out then
  (`Device::CanSitOut`); a CPU device cannot. `Device::last_commit` gives the figures a device counted
  of its last commit. The header owns the theory of devices and frames.
- `device_threads.h`: `OnEachDevice`, which has every device commit or
  render at the same time, each on a host thread of its own. Once every
  device has finished, it reports the first failure in the devices' order.
  The frame pipeline runs a render node's devices with it.
- `frame_render.h`: `FramePipeline`, the render of a frame's products on
  every device at once. A device moves to the next product as it finds no
  pass left. It goes back to a product it left when that product gets passes
  later. Frames render one after another, and the host finishes each product
  in order. A device that fails halts the render, unless it is a GPU whose
  passes go back while another device is left. That GPU sits out the rest
  of the run (`ProductEvents::SitsOut`). While the pipeline
  lives, the process's wait sampler samples at the render's pace
  (`include/umbra/base/machine/wait_sampler.h`).

Private headers (`src/device/pipeline/`):

- `frame_schedule.h`: `FrameSchedule`, where the devices are in one frame's
  products. The frame pipeline makes one per frame it adds.

The tests are in `tests/device/pipeline/`.
