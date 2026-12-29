# NVIDIA's libraries are used where they exist

## Why

umbra's GPU devices run on NVIDIA's hardware, through CUDA and OptiX. Much of
what that hardware does is not documented: how its ray tracing cores round a
triangle test, which memory accesses it merges, how its caches behave. Code
that depends on those details can only learn them by measuring.

A bounce ray on a GPU showed the cost. It met the surface it had just left,
because the hardware's triangle test rounds by the size of the triangle, along
every axis. umbra's offset counted each axis by its own numbers, which suits
the CPU's software test. A pull request measured the hardware across many
scenes, and wrote a bound of its own from the measurements. NVIDIA's OptiX
Toolkit already holds that bound, written by the people who designed the
hardware, with rigorous rounding, and tested on every transform that OptiX
has.

NVIDIA knows its hardware, and umbra can only guess at it. NVIDIA also keeps
its libraries in step with each new architecture, which umbra's own code
would have to follow by measuring again.

## The decision

- **Where NVIDIA ships a library that does what umbra needs, umbra uses it,**
  rather than code of its own. This holds even when umbra's own code exists
  and works: it is replaced.
- **Before code is written, NVIDIA's libraries are searched**: the CUDA
  Toolkit's libraries, CCCL, the OptiX SDK and the OptiX Toolkit.
- **A library comes in as the rest of the NVIDIA stack does**: a prebuilt
  download, pinned by version and SHA-256, in the `nvidia` stage of
  `docker/toolchain.Dockerfile`, with its row in `third_party/versions.md`
  (docs/maintaining.md, "Third-party dependencies"). Its code is called
  directly, as any dependency's may be
  (docs/adr/0032-a-bridge-is-not-a-gateway.md). umbra's rules hold at the
  call: typed values on umbra's side, no exception past it.
- **Its license must let umbra ship what it compiles from it.** A library
  whose license does not is left out, and the reason is written in an ADR.
- **The first library is the OptiX Toolkit's ShaderUtil**, whose
  self-intersection avoidance moves a GPU ray off the triangle it leaves.

## Considered options

- **umbra writes its own code, as it has.** Each piece is in umbra's style and
  shared with the CPU where it can be. But each rests on measurements of
  hardware that changes with every architecture, and a measurement covers only
  the cases that were measured.
- **umbra ports NVIDIA's code into its own files.** The code would follow
  umbra's style. But each NVIDIA release would have to be ported again, by
  hand, and a port drifts from its source.
- **A library is used case by case, when it is clearly better.** Each case
  would be argued again. The rule makes NVIDIA's library the default, and only
  its license an exception.

## Consequences

- GPU code calls NVIDIA's APIs, with their types (`float3`, `float4`) at the
  call, and umbra's typed values on both sides of it.
- The toolchain image carries more of NVIDIA's downloads. The weekly check of
  `python3 -m forge deps --check-downloads` watches each of them.
- Where the CPU and the GPU solve the same problem, the GPU may use NVIDIA's
  library and the CPU umbra's code. Their results then differ within the
  rounding each one allows.
- A library that NVIDIA stops maintaining stays until umbra replaces it, by
  another ADR.
