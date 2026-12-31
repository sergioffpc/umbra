# The memory a scene takes is checked by a command of its own, which syncs the frame

The maintainer decided this on 2026-12-30, in the triage of #1544. It is decided
and not built. #1584 builds the devices' estimates, #1585 the tree over the
stage's prims, and #1586 the command.

## Why

Running out of memory is one of the worst moments of a render on a GPU. umbra
handles it without a crash: a device whose memory is too small sits the frame
out, and a frame that fits no device fails the run with an error that names the
frame. But the user learns it only once the run has loaded the scene, minutes
into the run or hours into a farm's queue, and does not learn what took the
memory.

What a frame takes is known only after its sync. The geometry lies in the
stage's payloads, and dicing and the acceleration structures depend on the
camera. An estimate that says "it fits" and is wrong is worse than none.

## The decision

- **A command of its own**, `umbra check <scene> --render-settings <path>`,
  loads the whole stage and syncs the frame through Hydra, dicing included, as a
  render node does. Each device then estimates what it would hold, and nothing
  is committed. `umbra render --dry-run` stays as it is: it opens the stage
  without its payloads, and stays quick. The checks of a scene in #1528 go into
  the same command when they are built.
- **Each kind of memory has a range**, from a minimum to a maximum, for each
  device. The range is one number where the bytes are known: the host copies,
  the films, and on a GPU the acceleration structures, whose size OptiX gives
  without a build. It is a range where they are estimated, as Embree's
  structures and the CPU's path buffer are.
- **Each device gets one of three verdicts.** *It fits* when the maximum fits
  its memory. *It does not fit* when even the minimum does not, with the bytes
  too many. *It cannot tell* when its memory lies within the range, with the
  kind whose range causes it. The command never says that a frame fits when its
  maximum does not.
- **The memory is shown as a tree of the stage's prims**, each with the bytes of
  its subtree, as `du` shows a directory tree. The bytes of no prim, such as the
  films and the paths, are a node of their own. A user who has to cut memory sees
  where in the scene it lies.
- **What prims share counts once**, at the nearest common ancestor of its users,
  with the number of users: a texture bound by several materials, or a prototype
  of many instances. Each byte appears once, and the tree sums to the device's
  total. When that ancestor is the root, the node names up to three users.
- **The findings are hints** (docs/adr/0025-a-run-ends-with-measured-hints.md): what was
  measured, what explains it, and the remedy.
- **By default, every device of the machine and the first frame** are checked.
  `--devices` and `--frames` take the syntax of `umbra render`. A sync per frame
  costs minutes on a large scene, so checking many frames is asked for.
- **penumbra does not run the check.** The user runs it before submitting a job.
  Its `--json` is for scripts, with no contract with penumbra.

## Considered options

- **An estimate in `--dry-run`, from what is cheap to read**: the headers of the
  textures, and the counts of points. It stays quick, and misses the geometry
  in the payloads, dicing and the structures. Its "it fits" would be a guess.
- **Both**: a rough estimate in `--dry-run`, and the command. Two answers to one
  question, of which the quick one may be wrong.
- **One figure for each kind**, with a margin. It hides which kind is uncertain,
  and turns "cannot tell" into a guess.
- **Other layouts of the text**: a table by kind, the verdict first with the
  largest kinds, bars against the capacity, or one line with the details under
  `--verbose`. A table by kind says what kind of memory to cut, and not where in
  the scene it lies.
- **A shared item split among its users**, or listed apart. A split names no
  item whose removal saves its whole size. A list apart separates the item from
  the part of the scene that uses it.
- **penumbra runs the check as the first task of a job**, and places the render
  tasks on the hosts whose devices fit. It keeps a job off a host that is too
  small, at the cost of a sync per job, and ties the farm to the command's JSON.
- **penumbra runs the check when a job is submitted.** The check needs the
  scene and a machine with umbra's stack, which penumbra's server is not.

## Consequences

- A device gains an estimate of a change set that commits nothing. The CPU and
  the GPU device each implement it.
- The estimate counts bytes by prim, and not only by kind.
- `apps/umbra/README.md` and `apps/umbra/diagnostics.md` document the command,
  its verdicts and its hints.
