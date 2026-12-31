# A run uses one kind of device

This decision revises two others:

- docs/adr/0004-render-devices.md. A run uses CPU devices or GPU devices, and
  never both. It uses CPU devices unless told otherwise, and `--devices` always
  says the kind. Under ADR 0004, a run without `--devices` used every device of
  the machine.
- docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md. No
  frame is shared by a CPU and a GPU, and the `device-share` hint goes. The two
  kinds still share the math, and still give the same image within noise.

docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md first decided
it, under a title about image tiles. ADR 0088 is superseded, and this record
holds what it said of the kinds of device.
docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md decides the same for the
jobs of a render farm.

Everything that this decision decides is built.

## Why

Each pixel comes from one device: a device takes a zone of the image, and
renders every pass of it
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md). If a CPU and a
GPU shared a frame, their zones would meet in it. The two do not trace alike:
Embree and OptiX may find the edge of a curve in slightly different places, and
each kind may read a texture in its own way.

While every pixel mixed the passes of both kinds, as under
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md, the mix hid
such a difference. Between two zones it would show as a seam.

## The decision

- **A run uses CPU devices or GPU devices, and never both.** All the devices of
  that kind share each frame, on every render node.
- **CPU devices are the default.** They render any scene. A run uses GPU devices
  when it is asked to, so its look does not depend on which machines are free.
- **The kind holds for the whole run**, and not for one frame. Frames that took
  turns between the kinds could flicker. A resumed run keeps the kind it had.
- **`--devices` chooses the kind**, and always says it:

  | Value | The machine's own devices that render |
  | --- | --- |
  | `all,cpu`, the default, or `all,gpu` | every one of that kind |
  | `cpu0,cpu1` or `gpu0,gpu3` | those named, all of one kind |
  | `none,cpu` or `none,gpu` | none: only render nodes that join the cluster render, on that kind |

- **A render node has one kind too.** `umbra join` reads `--devices` in the same
  way, and takes `all,cpu` by default. A machine that offers both its CPUs and
  its GPUs to a cluster runs two render nodes, one with `--devices=all,cpu` and
  one with `--devices=all,gpu`.
- **The coordinator node tells the kind to each render node that joins.** A
  render node of the other kind takes no part in the run, and says so. It does
  not open the scene, so it holds little memory while it waits for the next run.

```text
 run 1, on GPUs   each frame:  zones ──▶ gpu0 and gpu1 of render node A,
                                         gpu0 of render node B
 run 2, on CPUs   each frame:  zones ──▶ cpu0 of render node C,
                                         cpu0 and cpu1 of render node D
```

A GPU speeds up a farm by rendering whole runs. A feature may come to one kind
of device first. Both kinds still aim at the same light, and their images match
within noise, as ADR 0071 asks.

A lost zone goes to another device of the same kind. The share by rate that
sizes a zone holds between the CPU devices of one render node, the NUMA nodes of
its machine, which may differ in speed
(docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md).

## Considered options

- **CPU and GPU devices in one frame, each with its zones.** Both kinds would
  have to give the same mean and the same noise, in every feature, forever. Any
  difference left would show as a seam.
- **CPU and GPU devices in one frame, each with its passes.** Every pixel would
  take the same share of its passes from each kind, so no seam would show. But
  each kind reads the textures of the whole image, and adaptive sampling waits
  for both at every decision. That is much work for the little a CPU adds to a
  GPU.
- **CPU and GPU devices in one frame, as RenderMan XPU does** (Christensen et
  al., "RenderMan XPU: A Hybrid CPU+GPU Renderer for Interactive and Final-frame
  Rendering", HPG 2025). Its images are a mix of pixels from both kinds, and a
  CPU image differs from a GPU one by 0.27% (root mean square) in the scene they
  compare. That rests on a ray tracer of its own, in C++ and CUDA. Its authors
  tried OptiX, and saw curves look different from their own code's. umbra traces
  with Embree and OptiX, and would have to write and keep such a ray tracer,
  without the GPU's ray tracing hardware. The gain depends on the scene:

  | Scene of the paper | GPU alone | CPU and GPU | Longer without the CPU |
  | --- | ---: | ---: | ---: |
  | A toy character, the alien | 17 s | 17 s | 0% |
  | Hair | 31 s | 26 s | 19% |
  | A furnished room, 1024 samples per pixel | 768 s | 615 s | 25% |
  | A cloud | 146 s | 81 s | 80% |

  The paper does not say how it shares out the passes of a pixel, nor whether
  several machines render one frame. If both kinds came to give the same image
  in umbra, this choice could be looked at again.

## Consequences

- **The CPU of a machine with a GPU does not help a run on GPUs.**
  docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md
  measured what it added at 1080p and 256 passes: the GPU alone takes 14% longer
  on the plane, and 7% longer on the cloud.
- **A machine without a GPU cannot speed up a run on GPUs.** It takes other
  runs, which the farm manager hands out
  (docs/adr/0054-penumbra-is-umbras-render-farm-manager.md,
  docs/adr/0089-a-penumbra-job-uses-one-kind-of-device.md).
- A run without `--devices` used the GPUs under ADR 0004, and uses the CPUs. A
  run on CPUs that leaves a GPU idle ends with the `idle-gpu` hint.
- The `device-share` hint of ADR 0071 goes. Its threshold came from a CPU that
  rendered beside a GPU, and nothing measures one for devices of one kind.
- A scene that does not fit in a GPU's memory renders on CPU devices.
- An image is the same up to rounding from run to run on one kind of device.
  Between the kinds, it is the same within noise.
