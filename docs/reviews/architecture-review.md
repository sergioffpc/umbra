# Architecture review

A review of umbra as a whole at commit `8bf805a` (`develop`, 2026-12-01),
against `docs/architecture.md`, `GLOSSARY.md`, ADRs 0001 to 0030 and
`CONTRIBUTING.md`. Domain terms are the glossary's; *module*, *interface*,
*seam*, *adapter*, *depth*, *locality* and *leverage* are used in their
design sense: a module is deep when a small interface hides much behaviour,
and a seam is where an interface lives.

Each finding is marked **verified** (the code that shows it was read, and
is cited) or **suspected** (inferred from a document or a pattern). Nothing
was built, run or reproduced: a verified finding is verified by reading.

## 1. Summary

Health is good where umbra is oldest (checked module graph, errors as values,
annotated locks, deep `cluster` and `discovery`); the risk is in its newest code.

1. **ADR 0027's frames in progress (#348 to #350, #386) have two defects**: a
   pass counter is read after it is destroyed, and a halt that races a commit
   can hang the run (findings 1 and 2).
2. **The protocol cannot grow without a new version**, and its bytes follow
   C++ layouts with no golden bytes: after 1.0, each addition is a major (3).
3. **`Workers` is one device only in name**: `Device` and the frame pipeline
   each carry a second path for it, where findings 1, 2 and 6 live (4).

## 2. Findings

Ordered by impact.

### 1. A product is named by the address of its pass counter, which is read after the counter is destroyed

- **Severity:** high. **Status:** verified by reading; not reproduced.
- **Concerns:** ADR 0027 ("Passes returned to a frame every device has
  left"); `docs/architecture.md` §6, "A distributed render".

**Evidence.**

- The render pass owns a product's pass counter in `Prepared`
  (`src/delegate/render_pass.cc:690`), and destroys it as the product is
  finished: `const std::unique_ptr<Prepared> prepared = std::move(prepared_);`
  with "Destroyed as Finish returns, once nothing views it any more"
  (`src/delegate/render_pass.cc:814-815`).
- The frame pipeline holds copies of each `ProductRender`, raw pointers
  included (`src/delegate/render_task.cc:452`, `renders.push_back(*render)`),
  until the whole frame is finished (`src/delegate/render_task.cc:399`).
- A device of the coordinator's, before each product and every 20 ms while
  it waits for the next frame, asks whether passes were returned to each
  product it has left (`src/delegate/frame_render.cc:827-832`, `:989-991`,
  `:933`). It asks *before* it looks whether the product is finished:
  `if (!remote.HasReturnedPasses(*At(products_, product).passes))`
  (`src/delegate/frame_render.cc:499`), the slot's check coming after
  (`:502-504`).
- `Workers` keys its tables by that address:
  `std::map<const device::PassCounter*, std::unique_ptr<ReturnedPasses>> returns_`
  (`include/umbra/remote/workers.h:890`), filled in `OpenProduct`
  (`src/remote/workers.cc:1985-1987`) and never erased. `HasReturnedPasses`
  finds the entry (`src/remote/workers.cc:2273-2277`) and
  `ReturnedPasses::HasReturned` dereferences the counter it was built with:
  `return !passes_->IsStopped() && !returned_.empty();`
  (`src/remote/returned_passes.cc:90-92`).
- The comment at `src/remote/workers.cc:1983-1984`, "The returned passes of
  the product the counter served before are no longer read", assumes a
  counter that outlives its product and is reused. Since each frame's
  `Prepared` is a fresh allocation, the entry of a finished product stays,
  pointing at freed memory.

**Why it matters.** On a coordinator with devices of its own and workers,
with a frame of two or more products, a device that reaches product 2 asks
about product 0, already merged: `HasReturned` reads a freed
`PassCounter::stopped_`. The slot's check then discards the answer, so the
image is not affected today, but it is a read of freed memory on every such
call, which AddressSanitizer would stop at, and `returns_` grows by one
entry per distinct counter address for the whole run. `render_workers_` and
`reserved_` (`include/umbra/remote/workers.h:893`, `:906`) use the same key,
so a counter allocated at a reused address can meet a stale entry.

**Proposed change.** Give a product an identity that the seam owns, with a
lifetime both sides can see: the workers' device hands the render pass a
handle for the product when it opens it, the render pass keeps the handle
beside the counter, and destroying it erases the product's returned ranges
and figures. Until then, two local repairs: check the slot under the
frame's lock before asking (`ReenterReturned`), and erase the `returns_`
entry when the product is finished. **Two-way door**: the interface is
internal to `device`, `delegate` and `remote`.

### 2. A halt that races a device's commit can leave a frame that never finishes

- **Severity:** high. **Status:** verified by reading; not reproduced.
- **Concerns:** ADR 0026 (suspend and cancel), ADR 0027;
  `docs/architecture.md` §6, "Suspending, cancelling and checkpoints".

**Evidence.**

- `FramePipeline::Schedule::Halt` sets the schedule's flag, then takes the
  schedule's lock, then halts each frame in turn
  (`src/delegate/frame_render.cc:1098-1105`).
- A device about to commit a frame reads only the schedule's flag: when it
  is set, it counts its commit as `Entry::kLeaves`
  (`src/delegate/frame_render.cc:958-961`), and then leaves through
  `LeaveAll` (`:982-985`).
- `LeaveAll` leaves product 0 "as the frame goes"
  (`src/delegate/frame_render.cc:541-545`), and `WhatLeaves` extends that to
  every later product only if the *frame's* flag is set or the product's
  counter is stopped (`:556-567`).
- Between the store of the schedule's flag and the halt of that frame,
  neither is true yet. The device then leaves product 0 alone and returns;
  the later products keep `slot.left > 0`, and `AwaitLeft`
  (`src/delegate/frame_render.cc:663-669`) waits for a leave that never
  comes.

**Why it matters.** With two or more render products, a suspend, a cancel
or another device's failure that lands in that window hangs the run instead
of writing its checkpoint: the case ADR 0026 exists for. The window is a
few lock acquisitions wide, and wider when the halt first stops the
counters of the older frame, each of which may call into `Workers`
(`PassCounter::Stop`, `ReturnedPasses::OnCounterStopped`). A second signal
ends the process as a failure, with the last periodic checkpoint.

**Proposed change.** `LeaveAll` leaves every product without asking
`WhatLeaves`: the device was told to leave, so the decision is made. More
generally, let one flag decide a halt, read under the lock that guards the
slots. **Two-way door.**

### 3. The protocol cannot grow without a new version, and its bytes follow C++ layouts

- **Severity:** high for the planned work. **Status:** verified.
- **Concerns:** ADR 0022, ADR 0024; `CONTRIBUTING.md`, "Compatibility
  policy"; `README.md:627-630`.

**Evidence.**

- A message of a kind the reader does not know ends the connection: "a
  message of unknown kind" (`src/cluster/frame.cc:82-88`). The 12-byte
  header has no flags and "never changes from one protocol version to the
  next" (`include/umbra/cluster/frame.h:12-22`); the greeting is exactly 16
  bytes (`src/cluster/handshake.cc:39-51`).
- Every payload is positional. A decoder fails on trailing bytes
  (`src/remote/change_set_wire.cc:311-313`) and on an enumerator above the
  last it knows (`src/remote/wire.h:164-174`).
- The leaves of the encoding are the bytes of C++ objects:
  `WireWriter::Put` takes any trivially copyable type
  (`src/remote/wire.h:54-58`). Whole structs (`IdCounts`, the light
  shapes), the order of `Light::Shape`'s and `ParameterValue`'s
  alternatives, and the implicit values of `PrimvarRate`, `Sidedness`,
  `ShaderKind`, `VarSource`, `MotionBlur` and others are the wire format
  (`src/remote/change_set_wire.cc`, `src/remote/messages.cc`). Only
  `ChangeFlags` has an explicit wire table.
- The tests round-trip and reject (`tests/remote/change_set_wire_test.cc`);
  none pins bytes. The fuzz corpus is regenerated when an encoder changes.
- The handshake compares the protocol version only
  (`src/cluster/handshake.cc:132`, `:156`). Before 1.0 that version is
  always 1 while "its frames, messages and payloads may change in any
  release" (`CONTRIBUTING.md:1374-1376`): two releases that differ refuse
  each other only if a decoder happens to fail.
- The film's layout is not on the wire: both ends derive it, and the
  coordinator checks the count of floats (`src/remote/workers.cc:2099`).

**Why it matters.**

- *What the 1.0 commitment costs.* The integrator is a placeholder, and
  the work behind it (#100 to #105, #97, #93, #233) adds render vars,
  integrator settings, light shapes, compiled shaders and texels. Each is a
  protocol change, and after 1.0 each is a major version of umbra.
- *What is hard to reverse.* The fixed header and greeting; fatal unknown
  kinds; a refactor of `include/umbra/device/render_data.h` that reorders an
  enum silently changes the protocol and nothing fails; "releases of one
  major version work together" (`README.md:630`) with no check that both
  ends compute pass `s` alike, which ADR 0021 depends on. A worker whose
  sampler or integrator differs returns a film of the right size and the
  wrong image, silently.
- A material's shader and a texture cross as absolute paths
  (`include/umbra/device/render_data.h:256-261`, `:313-314`), so a worker
  must see the coordinator's file system. ADR 0013 and ADR 0022 say
  compiled shaders and texels cross; freezing the protocol before they do
  freezes the paths.

**Proposed change.** Before 1.0, in this order:

1. Make the build part of the greeting while the version is 1 (umbra's
   version and commit), and refuse a peer of another build: the rule
   `CONTRIBUTING.md` states, enforced. **Two-way door** today.
2. Give every wire enum and variant an explicit wire table, as
   `ChangeFlags` has, and commit golden bytes of each message, so a layout
   change fails a test. **Two-way door.**
3. Decide how the protocol grows within a major, and record it in an ADR
   that revises 0022: at least, a receiver skips a kind it does not know
   (the length is in the header already), and the greeting carries what
   each end can do. **One-way door at 1.0**: the header and the greeting
   are what the commitment freezes.
4. Decide whether a major's releases must render alike, and if so what
   proves it (open question 1).

### 4. `Workers` is one device only in name

- **Severity:** medium, and the root of findings 1, 2 and 6. **Status:**
  verified.
- **Concerns:** ADR 0004, ADR 0022 ("one more device of its render"),
  ADR 0027; `docs/architecture.md` §5.

**Evidence.**

- `Device` carries a way out of itself: `remote_workers()`
  (`include/umbra/device/device.h:885`), which gives a second interface,
  `RemoteWorkers`, of five methods (`:788-838`) that only `Workers`
  implements (`include/umbra/remote/workers.h:244`). The class comment of
  `Device` states the exception to its own contract: "never two at once on
  one device, but on the device of remote workers" (`:841-849`).
- The frame pipeline asks five times which kind it drives
  (`src/delegate/frame_render.cc:404`, `:421`, `:820`, `:850`, `:909`) and
  has a second path for it: lanes, a thread that commits each frame, and
  `AwaitRoomFor` (`:429-463`, `:942-952`). The devices of the coordinator
  gain a third: `GoBack`, `FindReturned`, `RenderReturned`, `Revisit`
  (`:858-940`), which exists only when workers do.
- `include/umbra/device/device.h` owns sixteen types in 914 lines. Several
  have one client: `RemoteWorkers`, `PassFeed`, `ContinueWith` and
  `WorkerFigures` for `remote`; `CopyRequest` and the counter of missing
  passes for a checkpoint; `FilmMirroring` for a display; `BatchLog` for a
  trace. The GPU module compiles all of it to receive `FrameParameters`
  (`include/umbra/device/gpu/module_abi.h:35`).
- `Device::IsCounted` has three meanings. It keeps the diagnostic device
  out of a frame's figures (`include/umbra/device/device.h:887-893`); it is
  false for `Workers`, which renders, so that its workers are listed apart
  (`include/umbra/remote/workers.h:281`); and it decides whether a
  checkpoint waits for the device's copy of its film
  (`src/delegate/render_pass.cc:381-386`).

**Why it matters.** The seam between the render delegate and a device is
the one every device kind crosses, and it is shallow at exactly the point
ADR 0027 made hard: who may render which product of which frame, and when.
That knowledge is split between `FramePipeline::Schedule`, `FrameSchedule`
and `Workers`, joined by counter addresses and frame numbers that each side
counts for itself. A further device kind that renders several products at
once, or a second `Workers`, would need a fourth path;
`Schedule::RemoteOf` takes the first one it finds
(`src/delegate/frame_render.cc:846-856`).

**Proposed change.** Split what `device.h` holds along its reasons to
change, then move the seam:

1. Separate the files: the `Device` interface and frame parameters; the
   pass counter and its feeds; the host film and its hand-off; the trace of
   batches. No behaviour changes. **Two-way door.**
2. Replace `IsCounted` with what each caller asks: whether the device
   renders, whether its figures are its own, whether it answers a copy
   request. **Two-way door.**
3. Make the scheduling of products and frames one module with one
   interface that both a device of this machine and `Workers` satisfy: a
   device is asked for the next product it can take, and says when it
   leaves one; passes returned are the schedule's to hand out, not a
   question the pipeline polls `Workers` for. Two adapters exist already,
   so the seam is real. **Two-way door**, but the largest change here;
   design it before the wavefront integrator adds a third reason to change
   the same file.

### 5. A frame in progress has five keepers that agree by the order of calls

- **Severity:** medium. **Status:** verified.
- **Concerns:** ADR 0013 ("The prim is its only owner"), ADR 0027;
  `docs/architecture.md` §6, "A commit".

**Evidence.** Each of these counts the frames for itself and keeps two:

- `FramePipeline::Schedule::frames_` (`src/delegate/frame_render.cc:801`);
- `RenderTask::sets_` (`src/delegate/render_task.h:276`);
- `Session::State::slots` (`src/delegate/session.cc:245`);
- `FrameProgress::frames_` (`src/delegate/frame_progress.h:234`);
- `Workers::frames_` and `kept_`
  (`include/umbra/remote/workers.h:845`, `:873`), "numbered by the commits".

Lifetimes follow from the order the session calls them in, not from an
owner:

- A change set views the host copies; they are freed by
  `FreeCommitted` once `AwaitCommitted` returns
  (`src/delegate/session.cc:923-930`), which the session must call before
  each sync and at the last frame (`:967`, `:1025-1027`).
- `FramePipeline::Add` ends the process when called out of turn
  (`src/delegate/frame_render.cc:1028-1033`).
- A render pass keeps `frame_`, a pointer into the delegate's `committed_`
  (`src/delegate/render_task.cc:503`), which `TakeCommitted` empties as
  `Execute` returns (`src/delegate/hydra.cc:283`,
  `src/delegate/session.cc:681-682`). It is not read again, so nothing
  breaks; `product_` survives only because a vector's move leaves its
  elements in place, as the comment at `src/delegate/session.cc:698-699`
  says.

**Why it matters.** Each invariant holds today. None is local: a change to
when the app starts or finishes a frame (`apps/umbra/commands/render.cc:613-643`)
must keep five counters and three lifetimes in step, and the only guard is
an abort. Finding 1 is this kind of defect: two modules that each believed
the other owned the product.

**Proposed change.** One module in the render delegate owns a frame in
progress, from its sync to its write: its change set and the host copies it
views, its render passes and buffers, its statistics and its entry in the
checkpoint's progress. The session, the render task and the progress ask it
rather than index their own arrays by `n mod 2`. **Two-way door.**

### 6. Around its workers, the coordinator can wait without end, and can lose a worker's whole share of a product

- **Severity:** medium. **Status:** each part is marked.
- **Concerns:** ADR 0024 ("No pass is lost, and none is rendered twice
  into the merge"; "nothing ends the wait but a worker or an interrupt"),
  ADR 0026 (exit statuses 75 and 130); `docs/architecture.md` §6, "A
  distributed render".

No inconsistent lock order was found in `Workers`: `stage_mutex_`, then a
member's send lock, then `mutex_`, then a product's `ReturnedPasses`, kept
everywhere it was read. The defects are in what the locks are held across,
and in the accounting of a worker that fails.

**Evidence.**

- **(a) A wait a stop does not end.** *Verified.* `Workers::StartRun`
  waits with no way out but a join:
  `while (awaited_joins_ > 0 || (own_ == OwnDevices::kNone && OpenMembers() == 0)) { changed_.wait(mutex_); }`
  (`src/remote/workers.cc:1729-1732`), inside `Commit`, under
  `stage_mutex_` (`:1750-1751`, `:1778-1779`). A stop request halts the
  frame pipeline, which stops pass counters; no product is open yet, so
  nothing wakes it, and the host thread waits in `AwaitCommitted`
  (`src/delegate/session.cc:923-926`).
- **(b) The stage lock is held across sends and commits.** *Verified.*
  `Commit` holds `stage_mutex_` while every worker is sent the change set
  (`src/remote/workers.cc:1750-1770`); `AdmitLate` while a late worker is
  sent its snapshot (`:767-787`), on that worker's own reader thread,
  before its silence is watched (the watch starts in `Read`, `:983-985`);
  `CommitKept` while a device of the coordinator's commits each change set
  kept (`:2374-2386`). No send has a timeout; TCP keepalive is the only
  bound (`src/cluster/tcp_connection.cc:105-112`).
- **(c) A worker lost in a product's tail loses every pass it took of the
  product.** *Verified.* A worker's passes stop being held when it reports
  them taken, not when its film arrives (`CountTaken`,
  `src/remote/workers.cc:1357-1373`). In a product's tail every pass is
  taken and counted while the films are still on their way, so the passes
  are spent. `ReturnLost` then recalls the passes the lost worker counted
  beyond its film (`:1161-1180`), and `Recall` gives nothing back once the
  passes are spent (`src/remote/returned_passes.cc:66-69`).
  `docs/architecture.md` describes this as a recall that "comes once the
  passes are spent, every other device done"; it is the usual state of
  every product for about the length of its last blocks and its films'
  transfer.
- **(d) A leave after a loss makes the worker one that left.** *Verified
  flaw; the trigger is suspected to be rare.* `RecordLeave` sets
  `state.role = MemberState::Role::kLeft` whatever the role was
  (`src/remote/workers.cc:1655`). `TakeFilms` drops a film only while the
  role is lost (`:2075`), so a film kept before the loss is merged after
  its passes went back.
- **(e) A commit with no receiver wakes nobody.** *Verified; the
  consequence is suspected.* `Commit` returns at `if (receivers.empty())`
  (`src/remote/workers.cc:1766-1768`) without waking `changed_`, on which
  `RebuildTo` waits for `frames_` to pass the frame its device holds
  (`:2287-2289`). After the last worker has left, that is every commit.

**Why it matters.**

- (a) `umbra render --cluster=x --devices=none` with no worker yet ignores
  the first SIGINT or SIGTERM; a second ends it with status 1, not 130 or
  75, and a scheduler's SIGTERM waits out its grace period.
- (b) One worker that joins and stalls mid-snapshot holds every commit,
  every other worker's next frame and every rebuild until TCP gives up.
- (c) A worker that fails in the last moments of a product costs its whole
  share of that product, with a warning and exit status 0: one frame of a
  sequence noisier than its neighbours.
- (d) Passes merged twice weigh their samples twice.

**Proposed change.**

- (a) Give `Workers` the run control, and have every wait on `changed_`
  look at it.
- (b) Keep the stage lock for the order of messages on a data connection,
  which is what it protects, and send from a queue per worker outside it;
  watch a member's silence from its join.
- (c) Keep a worker's passes held until its film is taken in, or let a
  recall return them while the product's render is open, since a device
  of the coordinator's or another worker can still come back for them.
- (d) Leave a lost member lost.
- (e) Wake `changed_` whenever `frames_` changes.

All are **two-way doors**; (c) changes when a product ends, so decide it
with finding 4.

### 7. A cluster coordinator holds the stage three times at the first commit, and a periodic checkpoint holds nothing its workers render

- **Severity:** medium. **Status:** verified by reading; the cost is not
  measured.
- **Concerns:** ADR 0024 ("holds the stage a second time"), ADR 0026,
  ADR 0027.

**Evidence.**

- `Workers::Commit` copies every change set, byte for byte, into
  `kept.payload` (`src/remote/workers.cc:1756-1764`), beside the host
  copies it was written from and the copy of the stage `AdvanceStage`
  applies it to (`:1765`), whether or not any worker receives it.
- `Workers` does not answer a copy request: it is not waited for
  (`src/delegate/render_pass.cc:385`, `include/umbra/remote/workers.h:281`)
  and writes its host film once, when the product ends.
  `docs/architecture.md` says so: "their blocks in flight are not in it".

**Why it matters.** For larger scenes, the first commit of a coordinator
peaks at the host copies, the kept bytes and the copy of the stage, besides
each of its own devices' render data. For clusters where the workers do
most of the work, and always with `--devices=none`, a crash loses every
pass of every product that is rendering, whatever the checkpoint interval:
the checkpoint protects only products already merged.

**Proposed change.** Keep a change set once: apply it to the copy of the
stage and write late change sets from the copy, or keep the bytes and
build the copy lazily for the first late worker. For checkpoints, have a
worker send its film when its coordinator asks, as ADR 0022 already
describes for a display. The first is a **two-way door**; the second adds
a message, so decide it with finding 3.

### 8. The rule of ADR 0017 is kept by convention, and has drifted

- **Severity:** medium. **Status:** verified.
- **Concerns:** ADR 0017 ("Who calls what"); `src/ext/README.md`;
  `docs/architecture.md` §5 and §8.

**Evidence.**

- ADR 0017 declares three exceptions: Hydra's headers in the render
  delegate, Embree's API in the CPU device, OptiX's device intrinsics in
  the GPU's programs. `CONTRIBUTING.md:512-517` repeats "The three
  exceptions".
- The render delegate calls OpenSubdiv's API directly: eleven headers of
  `opensubdiv/far`, `bfr` and `sdc` (`src/delegate/subdivision.cc:67-77`),
  and links `OpenSubdiv::osdCPU` (`src/delegate/CMakeLists.txt`). The
  OpenSubdiv bridge only routes diagnostics: "This bridge only connects
  OpenSubdiv's process-wide diagnostics to umbra's log"
  (`include/umbra/ext/opensubdiv/opensubdiv.h:8-11`). No document declares
  this exception.
- The render delegate includes OpenUSD beyond Hydra: `usd/usd`,
  `usd/usdRender`, `usd/usdGeom`, `usd/usdShade`, `usd/ar` in eight files.
  It reads the stage itself (`src/delegate/session.cc:842-884`,
  `:1148-1174`), resolves and opens assets through Ar
  (`src/delegate/ies_profile.cc:67`, `:158`) and opens images through Hio
  (`src/delegate/material.cc:884`). `src/ext/README.md:94-96` allows
  "OpenUSD's"; ADR 0017 allows Hydra's, and sends "anything that can fail on
  OpenUSD's side" through the bridge.
- `device` includes OpenQMC, which has no bridge and no declared exception
  (`include/umbra/device/sampler.h:109`, `src/device/CMakeLists.txt`).
- The Embree bridge depends on `device`
  (`src/ext/embree/CMakeLists.txt`,
  `include/umbra/ext/embree/conversions.h:27`), and the CPU device on the
  bridge. The graph is acyclic, but `docs/architecture.md` §5 draws `ext`
  under `device`, and a bridge that converts light shapes holds some of
  the device's knowledge.

**Why it matters.** "Nothing stops a module from including a dependency's
headers but review" (ADR 0017). Three documents now state three different
rules, so review has no single rule to apply, and the integrator will add
OSL, OpenImageIO textures and OpenVDB to the devices, where the same
question returns.

**Proposed change.** Write the exceptions once, in a revision of ADR 0017:
either OpenSubdiv joins them, as Hydra did and for the same reason, or
`subdivision.cc`'s calls move behind the bridge. Then check the rule: a
forge check that lists the third-party includes of each module against an
allow-list costs little and ends the drift. Move the light-shape
conversion out of the Embree bridge into the CPU device. **Two-way door.**

### 9. `apps/umbra` holds logic that is not glue, where the policy is to write no tests

- **Severity:** medium. **Status:** verified.
- **Concerns:** `tests/CMakeLists.txt:5` ("only glues the modules together
  and has no tests"); ADR 0023 ("The report's schema is a contract"),
  ADR 0026, ADR 0030.

**Evidence.** Of about 8,500 lines in `apps/umbra`:

- the checkpoint's file layout and its reading back, with the run's
  identity and the refusal of a run that changed
  (`apps/umbra/checkpoint.cc`, 362 lines; `apps/umbra/resume.cc`, 398);
- the report's schema (`apps/umbra/stats_report.cc`, 585 lines);
- tev's protocol over a socket of its own (`apps/umbra/tev.cc`, 460
  lines);
- the frames of `--frames` and `--step`, and the rate as a fraction
  (`apps/umbra/frames.cc`, 262 lines);
- the emptying of a run directory, `std::filesystem::remove_all` on each
  entry (`apps/umbra/run_directory.cc:63-71`).

`tests/umbra/` went with #412, and with it the checkpoint's tests and the
cluster test of processes that ADR 0024's "Testing" section still describes.

**Why it matters.** This is the code that decides whether hours of render
are resumed or refused, what a script reads, and which files `--overwrite`
deletes. The decision to test only `src/` is sound for glue; these are
modules with interfaces of their own that happen to sit beside `main`.

**Proposed change.** Move them under `src/`, where the existing policy
tests them: a module for a run's files (run directory, checkpoint file,
report), and tev's display beside the other outputs. `apps/umbra` keeps
the commands, their options and the order of calls. **Two-way door.**

### 10. On the CPU, the hot path reads memory that is not the device's, and the checked region is a row, not a batch

- **Severity:** low today, medium once the integrator reads more per
  sample. **Status:** the reads and the annotation are verified; whether
  oneTBB allocates or waits inside a batch is suspected.
- **Concerns:** ADR 0003, ADR 0013; `docs/architecture.md` §8, "The hot
  path".

**Evidence.**

- `CpuDevice::Render` makes `camera` and `layout` on the stack of the host
  thread that drives it, before it enters the arena
  (`src/device/cpu/cpu_device.cc:143-151`), and hands their addresses to
  the batch (`:165`, `:170`). `BatchJob job` is on the same stack and every
  worker reads it (`src/device/cpu/render.cc:153-168`).
- `CpuDevice::State` is allocated by the constructor
  (`src/device/cpu/cpu_device.cc:102`), on the thread that creates the
  devices, not on the node. `Intersect` and `BaseColorOf` read it per ray
  (`:177-195`).
- The effect `[[clang::nonblocking]]` is on the row's lambda; the batch's
  lambda and `tbb::parallel_for` are not annotated
  (`src/device/cpu/render.cc:166-168`). ADR 0003 defines the hot path as
  "a batch, from its first pixel to its last".
- No `__rtsan::ScopedDisabler` exists in `src/`, `include/` or `apps/`:
  ADR 0003's known exception, OpenImageIO's texture cache, has no code yet.
- A device also touches, once per batch, the counter's stop flag, the
  progress and the copy request (`include/umbra/device/device.h:409`,
  `:498`, `:681`); the file's own comment still says the counter "is the
  only data the devices share" (`:46-47`).
- With a display, a device copies its whole film to the host after every
  batch (`include/umbra/device/device.h:682-690`), under a lock the
  display's merge holds for a whole film
  (`src/delegate/render_pass.cc:180`); the display reads every 250 ms.

**Why it matters.** The reads are a few cache lines and cost nothing
measurable now. They are still what ADR 0013 forbids, on the path the
integrator will make hundreds of times longer per sample, and nothing
checks the rule: placement is logged for the film and the sampler's cache
only.

**Proposed change.** Copy what a batch reads into the device's own state,
allocated on its arena, the state included. Annotate the batch, or say in
ADR 0003 that the scheduler's work between rows is outside the hot path.
Copy a film for a display when the display asks, as a checkpoint does with
its copy request, rather than after every batch: one mechanism instead of
two. **Two-way door.**

### 11. Two encodings of the change set and one ABI version are kept in step by hand

- **Severity:** low. **Status:** verified.
- **Concerns:** ADR 0013 ("The GPU module").

**Evidence.**

- `kModuleAbiVersion` is 7, with "Bump it whenever ModuleApi or
  ModuleStatus changes, or a type of the change set ... does"
  (`include/umbra/device/gpu/module_abi.h:42-46`). No static check ties it
  to a layout; the loader compares the integer.
- The types of the change set are walked field by field in the wire
  encoder and decoder (`src/remote/change_set_wire.cc`), in the diagnostic
  device (`src/device/diagnostic_device.cc`), in the CPU device's copies
  and in the GPU's.
- The CPU and GPU devices each have their own text for an id fault
  (`src/device/cpu/commit.cc:87-103`,
  `src/device/gpu/backend/held.cc:43-59`), their own colour tables and
  their own count of held bytes. The CPU applies the ids of
  `changes.textures` (`src/device/cpu/commit.cc:134-137`); the GPU backend
  never reads `changes.textures`, and keeps only the ids its lights refer
  to (`src/device/gpu/backend/light.cc:49-51`).

**Why it matters.** Adding a field to a prim means editing five walks, and
forgetting one compiles. The GPU and the CPU already differ on textures.

**Proposed change.** One description of each change-set type's members,
from which the wire, the diagnostic digest and a layout hash for the ABI
version are written. Share the id-fault text and the held-prims helpers in
`device`. **Two-way door.**

### 12. Simplifications

- **Severity:** low. **Status:** verified unless marked.

- **The diagnostic device is a validator shaped as a device.** It renders
  nothing (`src/device/diagnostic_device.cc:1766-1770`), is created only
  when the device component logs at debug, and costs the interface
  `IsCounted` and a film slot per product. Run it as a check of the change
  set in the committer instead; the devices listed then no longer depend
  on the log level.
- **Three polls where an event exists.** The stop watch polls the run
  control every 20 ms (`src/delegate/frame_render.cc:101`, `:1139-1152`), a
  device that waits for a frame polls `Workers` every 20 ms (`:106`,
  `:1003`), and a checkpoint polls the films every 5 ms
  (`src/delegate/frame_progress.cc:55`, `:215-217`). The first is forced by
  the signal handler; the other two have a condition variable on the other
  side.
- **Bridges ahead of their users.** `ext::osl` and `ext::openvdb` are
  initialized (`apps/umbra/commands/command.cc:55-59`) and otherwise used
  only to list a batch width (`apps/umbra/devices.cc:141`). They are
  decisions that precede code, which is allowed; the release image carries
  both libraries meanwhile.
- **`RenderProducts`** (`src/delegate/frame_render.h:250-253`) wraps a
  pipeline of one frame; only `tests/delegate/frame_render_test.cc` calls
  it.
- **`FilmMirroring` and `CopyRequest`** are two ways to ask a device for a
  copy of its film (finding 10).

## 3. Documents to update

| Document | What is stale or contradicted | Change |
| --- | --- | --- |
| `README.md:624-625` | "If a worker fails ... the render fails with an error that names it." The code returns its passes and goes on (`src/remote/workers.cc:1094-1119`), as `docs/architecture.md` and `src/remote/README.md` say. | Rewrite the paragraph. |
| `docs/architecture.md` §4, row "A frame renders in sample passes" | Cites ADRs 0014 and 0015, both superseded, beside 0021. | Cite 0021 and 0027. |
| `docs/architecture.md` §5, "inside the render delegate" (`:220`) | "The render pass creates the render buffers": the render task does (`src/delegate/render_task.cc:103-117`), as `src/delegate/README.md` says. | Correct the sentence. |
| `docs/architecture.md` §6 (`:619`, `:668`) | "frame in flight", which `GLOSSARY.md` says to avoid. | Say frame in progress. |
| `docs/architecture.md` §8, "Threads" | Omits the checkpoints' thread, the stop watch, the progress's timer and the thread of `Workers` that sends rebuilds. | List them. |
| `docs/architecture.md` §5, Level 1 | Draws `ext` under `device`; `ext::embree` depends on `device`. Says `core` holds "safety macros"; it also holds the system's figures, the version and build information and number formats (`include/umbra/core/`). | Redraw or fix the dependency (finding 8); complete the row. |
| `docs/architecture.md` §8, "Bridges" | "Only the bridges and the render delegate" call libraries, without the exceptions. | Point at the revised ADR 0017. |
| ADR 0001 | "All parallel work ... runs on one oneTBB thread pool": libaom encodes on threads of its own (`src/movie/encode.cc:511-514`), as ADR 0028 decides. Neither names the other. | Add "revised by 0028" and the exception. |
| ADR 0007 | Reads as built: spectral transport, the uplift table, a film in CIE XYZ, `chromaticities`. None is; the code says a color "has no spectral kind" (`include/umbra/device/render_data.h:173-175`). | Mark what is decided and not built, as the README's Status does. |
| ADR 0008 | "The OpenUSD bridge translates it": the render delegate does (`src/delegate/material.cc`). "A MaterialX bridge generates OSL": there is none. No header for 0017. | Add the header line; mark the compile as not built. |
| ADR 0017, `CONTRIBUTING.md:512-517`, `src/ext/README.md` | The ADR's module table lists five modules; `core`, `cluster`, `discovery`, `remote` and `movie` are missing. The three documents state three sets of exceptions, none of which matches the code (finding 8). The README describes eight of the thirteen bridges. | Supersede with an ADR that states the exceptions once and how they are checked; have the other two point at it. |
| ADR 0022 | "The control connection carries ... the frame parameters ... the progress"; "films workers send as they render" for a display. Neither is in the messages. Carries no header for 0024 or 0027. | Add the header lines; mark the display's films as not built, or drop them. Revise with the ADR of finding 3. |
| ADR 0024 | It has no header at all. "The snapshot [is] as of the last commit": it is as of the oldest frame in progress (`GLOSSARY.md`, ADR 0027). "The host copies are freed after each commit" (`:90`). "The coordinator starts rendering ... without waiting for workers": its first commit waits up to 5 s for the joins on their way (`src/remote/workers.cc:148`, `:1729`). "The run is lost: the operator starts it again, with `--frames`": ADR 0026 resumes it. Its "Testing" section describes a test of processes on a dummy interface, as its own CI job: it went with #412; a macro benchmark on a veth pair remains. | Add "revised by 0026 and 0027", correct the sentences, and rewrite "Testing" to what runs. |
| ADR 0025 | "A worker ... sends its hints with the figures of its render product": no message carries hints; the coordinator evaluates the workers' rules from its side. "A value only when the value follows from what umbra measured": the network hint prints the buffer umbra asks for, a constant sized for an assumed link (`src/delegate/hints.cc:358-362`). | Mark the first as not built; decide the second. |
| ADR 0013, `GLOSSARY.md:28`, `include/umbra/device/change_set.h:7`, `src/delegate/host_copy.h:34-35` | "The prim is its only owner, from the sync to the end of the commit", "live until the commit returns": the host copies live until every device has committed the frame, and are freed before the next sync (`src/delegate/session.cc:923-930`). `src/delegate/hydra.h:49-52` and `docs/architecture.md` §8 have it right. ADR 0013 also lists ids for instancers, which have none (`include/umbra/device/change_set.h:186-192`), and says "the change set carries the compiled shader" and texels: it carries networks and paths. | Revise the lifetime in the four places; mark materials and textures as decided, not built. |
| ADR 0012 | "For each frame, the CLI: sets the time ... runs `HdEngine::Execute` ... which ... executes the render pass" and "umbra's `HdRenderPass` runs the integrator": the session runs the engine, the render pass only prepares a product, and the devices render on the frame pipeline's threads after `Execute` returns. "Asset paths ... are resolved by Ar inside the bridge": the delegate resolves them. No header for 0021 or 0027. | Add the header lines and correct the three sentences. |
| ADR 0021 | No header for 0026, which replaced "resets to zero for each product" and "its count of passes" with a counter of the missing passes and pass ranges. "The render pass starts [the display's thread] as the product starts": it starts when the product is the oldest not finished. "Mirror" is `HostFilm` in the code. | Add the header line. |
| ADR 0026 | No header for 0027, under which a checkpoint holds two frames. The identity is said to hold "every option of the command that changes an image" (`:92`): it holds the version, commit, scene, settings, layers and files (`apps/umbra/checkpoint.cc:169-175`), and no option. | Add the header line; either store the options or say none changes an image. |
| ADR 0027 | "moves to N+1 again from N+1's snapshot": the code commits the change sets kept after N again (`src/remote/workers.cc:2369-2389`). Says nothing of the product's identity across the seam. | Correct the sentence; record finding 1's decision. |
| ADR 0003 | Defines the hot path as a batch; the checked region is a row (finding 10). | Decide and say which. |
| `include/umbra/device/device.h:46-47`, `:841-849` | "the only data the devices share"; the contract of `Device` with its exception. | Follow findings 4 and 10. |
| `GLOSSARY.md` | No entry for *stint*, *ledger*, *committer*, *session* or *batch*, which `docs/architecture.md` uses. *Block of passes* says a worker's devices take batches "from a counter of its own": it is a feed over the blocks (`include/umbra/remote/blocks.h`). *Phase* omits the checkpoint's write and the two of `umbra encode`. | Add the entries and correct the two. |
| `CONTRIBUTING.md`, "Repository layout" | "`tests/<module>/` ... mirroring the module tree of `src/`": the bridges have no tests of their own. | Say so. |

Superseding ADRs proposed: one for 0017 (finding 8); one that revises 0022
on how the protocol grows and what the greeting carries (finding 3).
ADR 0011 is still to be written (#101).

## 4. What is working well

Do not break these while fixing the findings.

- **The lock discipline.** `Workers`, `FrameSchedule`, `FrameProgress` and
  `HostFilm` annotate what each lock guards and what each function
  requires; `stage_mutex_` before `mutex_` is stated and kept; a member's
  outbox is filled under the lock and sent outside it. No thread is
  detached, and none outlives the object it reads.
- **The pass counter.** One atomic add per batch, on a cache line of its
  own, with the returned ranges beside it rather than in it. Findings 1 and
  4 are about what names a product, not about this.
- **`cluster` and `discovery` are deep.** A small interface hides framing,
  partial reads, the handshake and pairing; three adapters (TCP, memory,
  replay) make the seam real; the mDNS state machines take time and
  messages as arguments. The joins, leaves and failures of `remote` are
  tested over memory, with a clock the test steps.
- **Framing checks before it allocates**, and decoders check counts against
  the bytes left.
- **Devices share single-source code**, and both apply ids and plan
  acceleration updates through the same functions.
- **`docs/architecture.md` moved with the code**: ADR 0027's frames in
  progress were documented in the PR that built them.
- **Errors as values**, reported once by the caller that gives up.

## 5. Open questions

1. **Does a major's promise cover the image, or only the bytes?** If a
   coordinator and a worker of different releases must render the same
   pass alike, something has to prove it at the handshake. If not,
   `README.md:630` promises too much.
2. **Must a worker see the coordinator's file system?** Shaders and
   textures cross as paths today. ADRs 0013 and 0022 say they will cross
   as compiled shaders and texels; when, relative to 1.0?
3. **Is finding 2's window reachable in practice?** It needs a halt within
   a few lock acquisitions of a commit, on a frame of two or more
   products. A test that halts as each device commits would settle it.
4. **Does AddressSanitizer run a test with a coordinator's own devices,
   workers, and two products?** If it does, finding 1 should already fail
   it, and the reading is wrong somewhere; if not, that is the test to
   add.
5. **How large is a film at the planned render vars?** `kMaxFilmPlanes` is
   16 (`include/umbra/device/film.h:79`). A device's film, its host film
   and the render buffers each hold the data window per plane, and two
   frames' products may be in progress at once.
6. **Is NUMA placement real for small allocations?** Placement rests on
   the thread's memory policy at first touch; the C library reuses pages
   already touched, and oneTBB's threads move between arenas. Only the
   film and the sampler's cache are logged. *Suspected*, not measured.
7. **What does a CPU device do when oneTBB does not list its node?** The
   arena is then unconstrained while memory stays bound; two CPU devices
   would share every core. *Suspected.*
8. **What holds a worker failed when its devices hang but its heartbeat
   runs?** The heartbeat is a thread of its own, by decision (ADR 0024),
   and the wait for a product's films has no timeout
   (`src/remote/workers.cc:2030`). *Suspected*: such a worker holds the
   product for ever.
9. **Where does ADR 0011 leave the hot path?** The wavefront integrator
   (#100 to #105) decides queues, per-thread scratch memory and the
   texture cache's exception; findings 3, 4, 10 and 11 are cheaper to
   settle before it than after.
