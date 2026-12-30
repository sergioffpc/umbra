# Render devices are CPU NUMA nodes and GPUs, chosen per render

Revised by
docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md: a render uses
CPU devices or GPU devices, never both, and CPU devices by default.

Revised by
docs/adr/0096-a-run-uses-one-kind-of-device.md, which holds that decision
since ADR 0088 is superseded. `--devices` always says the kind of device. So
two things below no longer hold. "Without `--devices`, a render uses every
device": such a run uses every CPU device. And `--devices=cpu0,gpu0` names
both kinds, and is refused.
docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md settles how the
work is split between devices, where the text below names ADR 0021.

Revised by docs/adr/0012-umbra-is-a-hydra-renderer.md and
docs/adr/0013-devices-render-from-their-own-memory.md: each device keeps its
own copy of the geometry, a CPU device on its node. Each device renders from
its own memory only.
docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md settles how
the work is split between devices. The devices are the same on
`linux/amd64` and `linux/arm64`
(docs/adr/0062-gpu-devices-on-both-architectures.md). That ADR supersedes
the CPU-only arm64 of docs/adr/0029-linux-arm64-is-a-native-target.md.

umbra renders on devices:

- A CPU device is one NUMA node: its cores and the memory attached to them.
  CPU devices are named `cpu0`, `cpu1`, … by node.
- A GPU device is one GPU umbra can use. GPU devices are named `gpu0`,
  `gpu1`, … by their CUDA ordinal.

A machine with one socket and one GPU has `cpu0` and `gpu0`. A machine with
two sockets has `cpu0` and `cpu1`.

`umbra devices` lists every device with the hardware behind it. It is the
command's result, so it goes to stdout:

```
$ umbra devices
cpu0  AMD Ryzen Threadripper PRO 3975WX
      NUMA node 0: 32 cores, 64 threads, 125.6 GiB
      L1d 32.0 KiB, L1i 32.0 KiB, L2 512.0 KiB per core, 64 B lines
      L3 16.0 MiB per 4 cores, 128.0 MiB in 8 slices
      AVX2, Embree AVX2, OSL batched 8
gpu0  NVIDIA GeForce RTX 5070 Ti (sm_120)
      15.5 GiB, NUMA node 0
      driver 615.71, CUDA 13.4, OptiX 9.1.0
```

A GPU umbra cannot use is listed without a name, with the reason. An sm
below the minimum is one such reason. Cores that differ within a node are
listed in groups by their caches. Examples are Intel's P- and E-cores, or an
X3D part with V-Cache on one CCD.

`umbra render --devices=cpu0,gpu0` renders on the devices named. Without
`--devices`, a render uses every device: all the CPU NUMA nodes and all the
usable GPUs. When the render starts, it shows the devices it uses on stderr
(docs/adr/0002-cli-diagnostics-on-stderr.md).

A NUMA node is the unit for the CPU because it is the unit of memory
locality. Each CPU device renders on a oneTBB arena bound to its node's
cores. It renders from memory allocated on that node. A whole-CPU device
cannot do so on a machine with several sockets. On a machine with one node,
as most desktops are, the CPU is `cpu0` and nothing changes.

## Consequences

- Rendering on several devices at once, CPU and GPU together, is the
  default. The integrator therefore splits work between devices of very
  different speeds from the start.
- Each part reports what it knows about its devices:
  - core reads the CPU topology, caches and memory from sysfs;
  - the GPU module describes its devices through `ModuleApi`;
  - the Embree and OSL bridges report the ISA and the batch width they
    chose.
- A device name means the same on a given machine from run to run, so
  scripts can use it. CUDA's ordinals follow `CUDA_VISIBLE_DEVICES` and
  `CUDA_DEVICE_ORDER`, as in every CUDA program.
