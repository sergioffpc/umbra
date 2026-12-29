# guiding

A guiding field says from which directions light reaches each part of a scene.
A bounce asks it for a direction, and so goes the ways that light comes from
more often. This module reads a field: it finds the region of a point, gives
the density of a direction there, and draws a direction from it. Open PGL
trains the field, through the Open PGL bridge
(`include/umbra/base/bridge/openpgl/field.h`), and exports it as plain bytes.
The module reads those bytes with its own code, so that the CPU and GPU devices
read the field alike
([ADR 0071](../../../../docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md)).

The reader is single-source: clang compiles it into the CPU devices, and nvcc
into the GPU devices' kernels (`include/umbra/base/core/single_source.h`).
`src/render/backend/integrator/single_source_check.cu` compiles it with nvcc.
It neither allocates nor waits
([ADR 0003](../../../../docs/adr/0003-no-allocations-on-the-hot-path.md),
[ADR 0086](../../../../docs/adr/0086-nothing-on-the-hot-path-waits.md)). Its
densities are per steradian, typed by their measure
([ADR 0068](../../../../docs/adr/0068-densities-are-typed-by-their-measure.md)).

The bytes of a field come over the network. Host code checks them once, before
any device reads them, and copies them into typed arrays. A device reads those
arrays, or copies of them in its own memory
([ADR 0013](../../../../docs/adr/0013-devices-render-from-their-own-memory.md)).

The module depends on `core`, `math`, `quantity` and `density`. It stands on no
bridge: it knows Open PGL only by the layout of its bytes. It knows nothing of
paths, materials or devices. The integrator decides when a bounce reads the
field, and how it mixes the field with the material.

A newcomer starts with `guiding_field.h`. Public headers
(`include/umbra/render/backend/guiding/`):

- `guiding_field.h` explains what a guiding field, a region and a lobe are, how
  the lobes turn toward the point, how a point chooses among the regions near
  it, and how a direction is drawn.
  - `GuidingField`: the view of a field's arrays. `Choose` gives the region
    that answers at a point, or none outside the field's box and where the
    region has no lobes. `ChooseInto` makes the region in an optional that
    the bounce holds, so that the bounce never copies it.
    `MainDirection` gives the turned mean of the heaviest lobe in front of a
    surface, in the region that answers at its point, which the guiding render
    var shows.
  - `FieldSample`: a direction drawn, with its density.
- `chosen_region.h` explains how a chosen region computes its densities fast.
  - `ChosenRegion`: the region a bounce chose, read at its point. `Density`
    gives the density of a direction, and `Sample` draws one. A bounce keeps
    the one choice for its direction and for every density it needs. The
    region turns its lobes toward the point once, when it is chosen, and a
    density sums its lobes eight at a time, with the reader's own exponential
    (`FastExp`). `TimesCosine` multiplies the density by the cosine with a
    normal, as a guided bounce asks.
  - `Lobe`: a lobe of a region.
- `streamed_region.h` explains why a GPU device reads a region otherwise.
  - `StreamedRegion`: the region a bounce chose, as a GPU reads it. Its
    `Density`, `Sample` and `TimesCosine` answer as a `ChosenRegion`'s do,
    with the same math. It keeps nothing per lobe,
    and reads each lobe from the field's array again at each density, so that
    a GPU's thread keeps no 900 bytes in its slow local memory.
- `cosine_product.h` explains how the lobes of a region times the cosine with
  a normal are lobes again. It computes them one lobe at a time, and eight at
  a time for a `ChosenRegion`.
- `lanes.h` holds the arithmetic of eight lobes at a time: the group's
  numbers, and `FastExp`, an exponential that the processor computes for eight
  numbers at once.
- `field_layout.h` holds the elements of the arrays, laid out as Open PGL's:
  `Node`, `Region` and `Neighbour`, their indices and counts, and how a field
  chooses its region (`Lookup`) and turns its lobes (`Parallax`).
- `field_arrays.h` lists the rules that the bytes of a field keep.
  - `FieldArrays::Read`: checks the bytes and copies them into the arrays. It
    refuses the whole field at the first number that breaks a rule, and names
    it. The caller gives the largest κ that Open PGL writes, the Open PGL
    bridge's `kLargestKappa`, since the module stands on no bridge.
  - `FieldArrays::View`: the `GuidingField` of the arrays.

The tests are in `tests/render/backend/guiding/`. They compare the reader with
Open PGL's own code, through the bridge's `Distribution`, on fields that Open
PGL trained, and the `StreamedRegion` with the `ChosenRegion`. The benchmark
in `benchmarks/render/backend/guiding/` times the `ChosenRegion` against Open
PGL.
