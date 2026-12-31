# Architecture review

Reviewed: `develop` at commit `6d5d9d75be58900ff6b3cd91f6b565a942a6d40f`, on
2026-12-29.

Checked against:

- `docs/architecture.md`, read in full.
- `GLOSSARY.md`: the entries of the terms this report uses, read; the rest by
  its entry names and owner paths.
- `docs/adr/`: the directory holds 0001 to 0092, 92 files, and no number is
  absent. Read in full: 0086, 0088, 0091 and 0092. Read except their
  "Considered options": 0003, 0004, 0013, 0017, 0021, 0026, 0031, 0032, 0035,
  0036, 0037, 0040, 0044, 0057, 0059, 0071, 0075, 0078, 0087 and 0090. The
  short ADRs from 0001 to 0019 were read nearly whole. Of every other ADR only
  the opening was read: its status, what it revises and the first lines of
  its decision. A statement about one of those rests on that opening.
- `CONTRIBUTING.md` and `CLAUDE.md`: `CLAUDE.md` in full, `CONTRIBUTING.md`
  by its sections, with **Testing policy**, **Git flow** and **Pull requests**
  read.
- Work in flight: no pull request is open; about 70 issues are; the last five
  weeks of `develop` hold about 1330 commits.

Four subagents read parts of the code. A finding is marked *verified* only
where this review opened the cited lines itself. A finding that still rests
on a subagent's account, or on inference, is marked *suspected*.

The brief of this review is itself stale in two places, which **Documents to
update** lists: it holds "physical realism before artistic controls" as
settled, which ADR 0087 reverses, and it asks what tying the protocol version
to the major version costs, which ADR 0057 makes moot.

## 1. Summary

umbra is in good health. A tool enforces the module graph, and no dependency
runs the wrong way; the compiler checks the hot path; no fold counts a pass
twice. The three findings that matter most:

1. A render node that beats but no longer moves is never lost: a suspend
   then writes no checkpoint, and a product's tail can wait forever.
2. Every partial film crosses the network as the whole image, though a zone
   is a patch of it: the cost grows with resolution, vars and render nodes.
3. ADR 0088 holds five decisions and overtakes four ADRs; path guiding and
   "one kind of device" have no ADR of their own.

## 2. Findings

Ordered by impact.

### 1. A render node that beats but does not move is never lost

Issue: #1499 (the suspend) and #1500 (the tail rule).

Severity: **high**. *Verified* for the suspend and for the code of the tail
rule; the hang of the tail is *suspected*.

Evidence:

- Heartbeats come from a thread of their own on both sides:
  `src/coordinator/run/members.cc:657` (`Members::Beat`) and
  `src/network/service/render_node.cc:461`
  (`const std::jthread beating(Beat, ...)`). So a render node whose device
  thread hangs, on a file or in a driver, stays live.
- A suspend ends only when no render node is live:
  `src/coordinator/run/frame_run.cc:186`, `if (members_->HasLive()) return
  std::nullopt;`. `StartSuspending` sends `kStop` once
  (`frame_run.cc:196-203`). Nothing bounds the wait.
- The tail rule between render nodes refuses a zone to a slower render node
  when a faster one is counted: `src/coordinator/run/frame_passes.cc:367-370`.
  `OtherRatesOf` leaves out only `!other->IsLive() || other->fit == 0U`
  (`frame_passes.cc:385`). `fit` is an optional that `Run::Announce` resets
  for each frame (`src/coordinator/run/run.cc:788`), and an empty optional is
  not equal to 0. So a render node that has not committed the frame counts,
  with its rate of the frame before. `frame_passes.h:281` says "The render
  nodes other than `member` that render the frame".
- `FrameRun::Committed` sets `fit` and serves no waiting request
  (`src/coordinator/run/frame_run.cc:334-343`).
- The learning phase waits in its tracing stage for the last `kSamples`
  (`src/coordinator/run/frame_learning.cc:279-281`), with no bound either.

Why it matters. ADR 0053 gives the scheduler a grace period between SIGTERM
and SIGKILL, in which "the run folds its render nodes' films and writes the
checkpoint". With one hung render node, the coordinator node waits out the
grace period and is killed, and the run loses what it folded since the last
periodic checkpoint, up to 15 minutes. That is the case in which a farm most
needs the suspend to work. The tail is rarer: in frame 2 or later, the
fastest render node sits the frame out or hangs in its commit, a slower one
is refused the last zone, and no event serves its request again.

Proposed change. Give each wait a bound on progress, not on liveness: after
`kStop`, a render node that neither sends a film nor leaves within a bound is
lost, as a silent one is, and its passes go back to the ledger. Count in
`OtherRatesOf` only the render nodes whose `fit` holds a value above 0, and
serve the waiting requests when a commit arrives. Two-way door: it changes
the coordinator node alone, and no format.

Since the last review. A run that waits forever on a render node that is
present and does nothing stands since the review of commit `216d0f96` (its
finding 3). That review's case is fixed: a joining render node is judged
silent as a live one is (`src/coordinator/run/members.cc:342-351`). The case
of a render node that beats and does not move stands.

### 2. A partial film crosses the network as the whole image

Issue: #1501.

Severity: **high** for the distributed renders that umbra is built for.
*Verified.*

Evidence:

- `src/network/protocol/film_sender.cc:43-56`: the sender takes the whole
  count plane and every var's whole plane.
- `src/contract/film/product_film.cc:194`: `if (floats != layout_.floats)`
  refuses a film of any other size.
- `include/umbra/contract/film/host_film.h:177`: "A pixel of a zone that
  `passes` does not hold has a count of 0."
- `include/umbra/contract/film/product_film.h:42`: "the second buffer holds
  the new film everywhere", so each fold also writes every pixel.
- ADR 0088 makes the unit of work a zone, "a run of a product's image tiles",
  a patch of the image. The film that reports the zone kept the shape it had
  when a pass covered every pixel (ADR 0021).

Why it matters. The code's own figure is "A film of 48 bytes per pixel has
398 MB at 4K. A network of 1 Gbit/s carries it in 3.2 s"
(`src/network/service/outbox.h:28`). The film interval is T = N·C/f with
f = 0.1, and at most 60 s (`include/umbra/coordinator/run/film_interval.h:100`
and `:106`, "It holds even when the films then take more than f"). With that
figure, two render nodes already reach the 60 s limit, and at about 18 render
nodes the one grant of a product is busy all the time. An 8K image has four
times the bytes. The open issues add planes: variance vars, Cryptomatte and
deep pixels. And the cost `C` is the time from the grant to the fold
(`src/coordinator/run/frame_measures.cc:234`), so a slow link of one render
node lengthens T for that render node alone, while its film holds the
product's grant. The image that ADR 0090 shows before a frame is finished
moves no faster than T.

Proposed change. A partial film carries the image tiles of its zones, and no
others. Its header names them already (`ZonePasses`). The product film folds
those image tiles, and keeps the rule that nothing reaches the current buffer
before the film is whole: the second buffer takes the image tiles touched,
and the swap is by image tile. Two-way door: under ADR 0031 and ADR 0057 a
wire change is a new build. The checkpoint format does not change.

Since the last review. The review of commit `216d0f96` asked, as an open
question, whether the coordinator node's two buffers for each product fit
its memory once deep pixels and Cryptomatte multiply a film's floats. That
question stands, and this finding is its side on the network.

### 3. ADR 0088 carries five decisions, and overtakes four ADRs

Issue: #1502.

Severity: **medium**. *Verified*, in the documents.

Evidence. `docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md`
has 546 lines and these decision sections (`:94`, `:108`, `:192`, `:214`,
`:241`, `:295`): image tiles in one go, "Path guiding learns before the image
renders", the image tile order, "A render uses one kind of device", and "The
holder of a zone decides where it stops". Its title names the first.

- Path guiding has no ADR of its own. A search of `docs/adr/` for "guiding"
  finds 0088, and mentions in 0068 and 0092.
- ADR 0021 is titled "A frame is rendered in sample passes that devices take
  from one counter". Its choice was to split the samples and not the pixels.
  ADR 0088 splits the pixels again. ADR 0021 is marked "revised".
- ADR 0044 is titled "Adaptive sampling decides at pass boundaries". Its
  revision note says: "The coordinator computes no mask, and the decision
  points are no barriers" (`docs/adr/0044-...md:3-6`). The title's decision
  is gone.
- ADR 0078's case was a CPU device beside a GPU. ADR 0088 forbids that run.
  The note in ADR 0078 says only "the limits count image tiles in place of
  passes" (`docs/adr/0078-...md:3-5`).
- ADR 0004 still says "Without `--devices`, a render uses every device"
  (`docs/adr/0004-render-devices.md:48`), under a revision note.
- ADR 0088 itself still holds a decision that is not built: "Everything that
  this decision decides is built ... except adaptive sampling (#233)" (`:20`).

Why it matters. `CLAUDE.md` sends a reader to "0021 *A frame is rendered in
sample passes that devices take from one counter*, revised by 0088" for
eleven modules. To learn how work is split today, a reader joins 0021, 0036,
0040, 0058, 0071, 0078 and 0088 and discards most of the first and the last
three. The newest subsystem, path guiding, is found only by someone who knows
to look in an ADR about image tiles.

Proposed change. Three ADRs, each superseding what it replaces: one that
states the split of work as it is (zones, image tiles, steps, the feed and
the ledger), superseding 0021 and 0078 and the work-splitting part of 0071;
one for path guiding and its learning phase; one for "a run uses one kind of
device", revising 0004. ADR 0044 is superseded by the adaptive sampling
section, once that is its own ADR or built. Two-way door.

### 4. Path guiding makes the forked render node a node unlike the others

Issue: #1503, and #1504 for the training thread.

Severity: **medium**. *Verified.*

Evidence:

- Only a run with a forked render node learns:
  `src/coordinator/run/frame_learning.cc:158-160` returns
  `kNoOwnRenderNode` otherwise. A `--devices=none,cpu` run renders every
  frame unguided, with a warning.
- The phase picks the member whose origin is `kForked`
  (`frame_learning.cc:240`), and the run fails when that member is gone
  (`:346-352`), has no device with room (`:253-257`), or left before the
  frame (`:387-393`). Other render nodes may be rendering.
- The origin is what the render node says of itself:
  `src/coordinator/run/members.cc:528`, `member.origin = ready.origin;`.
- The coordinator node trains the field, on a thread it starts at
  `frame_learning.cc:430`. That thread calls no `ConfigureThread`.
  `include/umbra/base/thread/thread_setup.h:62-68` says "Call it first on
  every thread that umbra starts": the thread has no name, no alternate
  signal stack for a crash report, and not the floating-point mode of the
  others. It is the only thread of both tables of
  `docs/architecture.md` §8 that is missing there (`:3506-3517`).
- `src/coordinator/run/CMakeLists.txt:31` links `base::bridge::openpgl`.

Why it matters. ADR 0037 gives a run one shape: every render node is reached
over one TCP connection, local or remote. Guiding adds a second shape. On a
farm, a coordinator node that renders nothing gets no guiding at all. A run
with ten healthy render nodes fails when the eleventh, the forked one, runs
out of memory. And the coordinator node, which "has no devices"
(ADR 0035), now runs a training of Open PGL on the process's thread pool,
with memory that grows with the samples (`frame_learning.cc:277-279` adds
them with no limit).

Proposed change. Let the coordinator node choose the render node that learns:
the first to commit the frame, and another when that one is lost before the
field is trained. The forked one remains the usual choice, and stops being a
kind. Call `ConfigureThread("training")` first in the training thread, and
add it to the thread table. Two-way door.

### 5. Adaptive sampling does not fit the ledger's unit

Issue: #1505.

Severity: **medium**. *Suspected*: no code of adaptive sampling exists, so
this is inferred from the structures it will meet.

Evidence:

- `include/umbra/contract/film/zone_passes.h:62-66`: a `ZoneCount` is a zone
  and one count of passes, "of each of its image tiles". `:23-24`: "the
  passes of an image tile that the image holds are always its first ones".
  `PassLedger` (`include/umbra/contract/pass/pass_ledger.h`) keeps its four
  places of a pass in that unit.
- ADR 0088 decides the error "for each block of 8 × 8" (`:302`), so the
  blocks of one image tile of 16 × 16 stop at different passes. And "A zone
  whose pixels hold passes already comes with their estimates" (`:311`):
  data for each pixel goes from the coordinator node to a render node, which
  no message does today.
- `include/umbra/contract/film/film_layout.h:116-117`: "umbra gives every
  pixel the same number of passes."

Why it matters. Adaptive sampling is the next large feature and the one the
design of ADR 0088 was made for. The ledger answers "which passes of this
image tile are folded" with one number. With blocks that stop, the answer
has four values in an image tile, or the ledger keeps counting image tiles
and a block that stopped is "rendered" with zero samples. The lost zone, the
resume and the checkpoint all read that answer.

Proposed change. Before building #233, decide in its ADR what the ledger
counts once blocks stop: either the image tile stays the unit and a stopped
block is a pass with no samples, or the unit becomes the block. Decide with
it how the estimates travel (finding 2 applies: a message that carries the
image tiles of a zone can carry their estimates). One-way door once
checkpoints hold the new unit across builds; today a checkpoint is read only
by the build that wrote it, so it is still two-way.

Since the last review. That adaptive sampling is decided and its fit with
the rest is open stands since the review of commit `216d0f96` (an open
question there). ADR 0088 has answered that review's question, the wait at
each decision point, by letting the holder of a zone decide.

### 6. An error of a frame's rounds ends the run without the frame's checkpoint

Issue: #1506.

Severity: **medium**. *Verified.*

Evidence. `src/coordinator/run/run.cc:251-256`: when `RunFrame` returns an
error, `Run` returns it. The path that writes the checkpoint of an abandoned
frame, `Abandon`, is reached only through `Stopped` (`run.cc:486`).
`Members::Next` returns such an error when the accept thread has failed
(`src/coordinator/run/members.cc:320-322`), though every connected render
node is healthy.

Why it matters. A frame that has rendered for hours ends on an error of the
listener, and keeps only its last periodic checkpoint.

Proposed change. Route every error of a frame in progress through `Abandon`,
so the frame's films are saved first. Treat a failed listener as "nobody
joins any more", and go on with the render nodes that are connected. Two-way
door.

### 7. Three places where the hot-path rules are not literally true

Issue: #1507.

Severity: **low**. *Verified* for the first two, *suspected* for the third.

- ADR 0086 forbids "On the CPU, a variable that several threads write, atomic
  or not" and says "There is no exception"
  (`docs/adr/0086-...md:42-47`). `src/device/cpu/stages.cc:371`,
  `output.taken.fetch_add(kept)`, is in `KeepSamples`, a stage of the
  learning render, once for each wave of each thread.
- ADR 0013 says devices take work "from one counter, touched once per batch"
  (`docs/adr/0013-...md:240`). Since ADR 0088 a thread writes shared atomics
  after each step of an image tile: `src/device/cpu/zone_render.cc:456-467`
  (`rendered_.fetch_add`, `counter_->Rendered`, `Measured`). It is outside
  the nonblocking function, and a step is about 4096 samples.
- ADR 0013 says "A device's hot path reads only its own memory ... On a CPU
  device, that memory is its NUMA node's" (`docs/adr/0013-...md:35-38`). The
  pixel filter's start table is read "from the program's constants"
  (`include/umbra/render/backend/pixel/pixel_filter.h:280`). It is 1 KiB and
  never written.

Why it matters. None of the three costs time that a render shows. But ADR
0086 says no tool sees a variable that several threads write, so the rule
lives by review, and a rule with silent exceptions stops being one.

Proposed change. Give each thread its own run of the learning output, as the
path buffers do, or state the exception in ADR 0086. Reword ADR 0013's "once
per batch" to the step. State that constants of the program are read by
every device. Two-way door.

### 8. A Release-only failure is held off by a list of two files

Issue: #1508.

Severity: **low**. The text is *verified*; the mechanism is *suspected*.

Evidence. `src/device/cpu/CMakeLists.txt:46-55` gives default visibility to
`zone_render.cc` and `split_image_tiles.cc` in Release, because otherwise
"the group's wait returns before its tasks have run". `ZoneRender` rests on
that wait. `cmake/UmbraCompiler.cmake:23-25` says the bridges and four
modules of the render frontend are "the only code that includes third-party
headers", which `src/device/cpu` (oneTBB, at `zone_work.h:322`, `arena.h:69`)
and `src/base/thread/thread_setup.cc:55` contradict: both subclass a class of
oneTBB in files outside the list.

Why it matters. A pull request into `develop` builds Debug only. A new file
that names `tbb::task_group` passes its checks and fails in the nightly, as a
wait that returns early, which looks like a data race.

Proposed change. Decide by target, not by file: a module that includes a
third-party C++ header with virtual functions keeps default visibility, as a
bridge does, and a validator finds the includes. Correct the comment. Two-way
door.

### 9. A device's standing has two owners

Issue: #1509.

Severity: **low**. *Suspected*: the lines are read, the race is not traced.

Evidence. A device that runs out of memory at a commit is retired inside the
commit (`src/render/frontend/session/frames_in_progress.cc:335-336`), and
stands out in the pipeline's schedule only after the commit returns
(`src/device/pipeline/frame_render.cc:259-262`). `CanSitOut` reads the
schedule's standings (`frame_render.cc:404-406`). The file says "A device
that ran out of memory at a commit has counted itself out too"
(`frame_render.cc:64-65`), which holds only from then on.

Why it matters. Between the two moments, a second device that fails may find
the first still in the run, and sit out. Then no device renders and nothing
halts. With finding 1, the coordinator node does not notice.

Proposed change. One owner: the schedule records the standing under its lock
before the commit returns. Two-way door.

### 10. `contract` holds one module's policy, and `provenance` brings bridges under `network`

Issue: #1510.

Severity: **low**. *Verified.*

Evidence:

- `include/umbra/contract/pass/pass_ledger.h` is included by `coordinator/run`
  alone, besides its own group. It is the coordinator node's record of who
  holds which passes, and says so: "only the coordinator node's receiving
  thread calls it".
- `src/contract/provenance/stage_identity.cc:38-39` includes the OpenColorIO
  and OpenImageIO bridges, and `src/contract/provenance/CMakeLists.txt` links
  them. `network/protocol` and `network/service` depend on `provenance`
  (`src/network/protocol/CMakeLists.txt:22`), so they link both libraries for
  a hash. `docs/architecture.md:523` names `metric` as "the exception" that
  reaches a bridge.

Why it matters. `contract` is what modules agree on. A reader who looks for
how the coordinator node hands out work finds half in `coordinator/run`
(`frame_passes`) and half in `contract/pass`. The lint passes, because the
group order allows it.

Proposed change. Move `PassLedger` beside `FramePasses`. Let `provenance`
hold the identity as values, and let the caller that has the bridges compute
the hashes. Name `provenance` in the architecture's list of exceptions until
then. Two-way door.

### 11. The same share-and-tail rule is written twice, and its first copy has one kind of user

Issue: #1511.

Severity: **low**. *Verified.*

Evidence. Between the devices of a render node:
`include/umbra/contract/pass/zone_size.h`, `takers.h` and `other_devices.h`,
with their sources about 900 lines. Only the CPU device uses them
(`src/device/cpu/zone_render.cc:303`, `Taking().StepAside()`); a GPU takes a
fixed zone (`src/device/gpu/zone_steps.cc:139-140`). Between the render
nodes of a run: `src/coordinator/run/frame_passes.cc:347-379`, with its own
share and its own refusal. `CLAUDE.md` lists ADR 0078 for `device/gpu` and
`device/pipeline`, which hold no code of it.

Why it matters. Since a run has one kind of device, the first copy serves the
NUMA nodes of one machine, which differ little in speed. The second copy is
where finding 1's tail hang lives.

Proposed change. Measure whether stepping aside between NUMA nodes of one
machine shortens a product. When it does not, the 63 seats of `Takers` and
the tail rule of `zone_size` go, and the share by rate stays. Two-way door.

### 12. Mechanisms written more than once in the network path

Issue: #1512.

Severity: **low**. *Verified* for the outboxes and the dead field; the
chunked transfers are *suspected*.

- Two outboxes: `src/network/service/outbox.h` and
  `src/coordinator/run/member_outbox.h`, 576 lines together. Each is a queue,
  a thread and a condition; one adds the film between messages, the other the
  watch of a send that no longer moves.
- Three chunked transfers beside the film's:
  `include/umbra/network/protocol/learning_messages.h:119`, `:153` and
  `:196`, each with its own `ChunksOf` or assembly.
- `RunMessage::current_frame` is written and coded
  (`src/network/protocol/protocol.cc:289` and `:447`) and read by no code.

- `SilenceWatch` (`include/umbra/network/protocol/liveness.h`) has the render
  node as its one user. The coordinator node judges the same silence by hand
  (`src/coordinator/run/members.cc:349-351`).

Proposed change. One outbox in `network/service`, with the film and the watch
as options. One chunked transfer, with the limit and the element as
parameters. A `SilenceWatch` for each member. Drop the field. Two-way door.

Since the last review. `SilenceWatch` with one user stands since the review
of commit `216d0f96` (its finding 8). That review's other pair, the frame
rate computed twice, is gone. The outbox it proposed for the coordinator
node is built, as a second class.

### 13. Counts from the network wrap, and three stores have no limit

Issue: #1513.

Severity: **low**: only a render node that holds the cluster token reaches
them. The wrap is *verified*, the stores are *suspected*.

Evidence. `src/coordinator/run/frame_passes.cc:136`, `both.Add(lost)`, adds
counts whose sum wraps (`include/umbra/base/quantity/index.h:103-105`,
`value_ = static_cast<Rep>(value_ + other.value_)`). A `kPassesLost` with a
count near 2³² passes the check that it does not lose the film that is
arriving. The samples of a learning round (`frame_learning.cc:277-279`) and
the commits kept for each `kCommitted` (`frame_run.cc:344`) grow with what a
render node sends.

Why it matters. ADR 0059 says input from outside is never asserted, and the
decoding honours it everywhere else that was read. These are the places
where a faulty render node, not a hostile one, can still make the
coordinator node count wrong or grow.

Proposed change. Check the sum before adding, and bound the samples of a
round by `kLearningPasses` and the small images' pixels. Two-way door.

Since the last review. A message that decodes and whose numbers are wrong
costing more than its sender stands since the review of commit `216d0f96`
(its finding 2). That review's case is fixed: a film's passes are checked
against what the ledger says its sender holds. The cases above are new.

### 14. Lock orders are kept by prose

Issue: #1514.

Severity: **low**. *Verified* for `ZoneRender`; the absence of an inversion
is a subagent's account.

Evidence. `src/device/cpu/zone_work.h:324`: "The lock of the fields below, up
to the atomics", with no `UMBRA_GUARDED_BY`, though `HostFilm` uses the
annotation (`include/umbra/contract/film/host_film.h:261`). No file declares
an order between two locks, and several chains nest three or four (the
schedule, the frame schedule, the zone feed, the feed board).

Proposed change. Annotate `ZoneRender`'s fields, and declare the order of the
nested chains with the thread-safety attributes, so clang checks them.
Two-way door.

### 15. `apps/umbra` is outside the module check

Issue: #1515.

Severity: **low**. *Verified* for the check; which files belong in a module
is a judgment.

Evidence. `forge/modules.py:111`: `MODULE_ROOTS = ("src/", "include/umbra/")`.
`apps/umbra` has about 19 300 lines, more than any group but `render` and
`device`. It holds the plan of the movies (`apps/umbra/movies.cc`, 643
lines) beside a `movie` module, and the choice of devices
(`apps/umbra/devices.cc`). `CONTRIBUTING.md:1588` says it "mostly glues".

Proposed change. Move the movie plan to `movie` and the device choice to
`device/pipeline` or `base/machine`, where tests reach them, and give
`apps/umbra` a row in the module check. Two-way door.

Since the last review. A part of the code that the proof of the layers does
not see stands since the review of commit `216d0f96` (its finding 4). What
that review named is fixed: the check reads includes
(`forge/modules.py:572`, `stray_includes`) and the GPU module's headers.
`apps/umbra` is what it still leaves out.

## 3. Documents to update

Issue: #1516, for what the issues of the findings do not cover.

`docs/architecture.md`. That it describes the devices of the ADR before the
newest one stands since the review of commit `216d0f96` (its finding 6); the
places that review named are corrected, and these are new:

- `:276`, the table of the two execution strategies: "In a buffer of each
  thread, small enough for its caches". ADR 0092 drops that
  (`docs/adr/0092-...md:4`, and `:43` says the architecture no longer says
  it).
- `:414-418`, the drawing of level 1: the backend box lacks `guiding`.
- `:828`: "and they share a frame". A run has one kind of device (ADR 0088).
- `:922-952`, the messages of a run at level 2: add `kLearn`, `kSamples`,
  `kField` and `kSmallImage`, which only §6 shows (`:2280-2286`).
- §4: add a row for path guiding, which is on unless the stage says
  otherwise.
- `:3470-3475`, the users of the thread pool: add the training of Open PGL.
- `:3506-3517`, the threads of a coordinator node: add the training thread.
- `:3437-3438`, "Every render node renders every pass with that field": add
  the case that ADR 0088 allows, a frame resumed with `--devices=none,...`,
  whose later passes are unguided.
- `:523`: name `provenance` with `metric` as a module of `contract` that
  reaches a bridge.

ADRs:

- New ADRs as finding 3 proposes: the split of work as it is, superseding
  0021 and 0078; path guiding; one kind of device per run, revising 0004.
- 0044: supersede, or retitle; its title's decision is gone.
- 0004 `:48`: "Without `--devices`, a render uses every device".
- 0013 `:240`: "touched once per batch".
- 0086 `:42-47`: the learning output's atomic, or change the code.
- 0036 `:20-22`: names `include/umbra/delegate/session.h`, which is
  `include/umbra/render/frontend/session/session.h`.
- 0071's revision note still says "sweep", an option that ADR 0088 rejects.
- Decisions changed by an issue number alone, with no ADR: 0017 and 0036
  (#657), 0033, 0037 and 0074 (#1078), 0073 (#1275, #1403), 0074 (#1211,
  #1287), 0085 (#1389). Each "Revised by #N" note is a decision. Fold each
  into the ADR's text, or write the ADR.

`CLAUDE.md`:

- `:87`: "0014 ..., revised by 0088, by 0021". ADR 0088 does not revise 0014.
- `:40`: 0069 is listed twice.
- The "revised by" notes follow no rule: 0021 shows 0088 alone, of the ADRs that its
  header names (0026, 0027, 0043, 0044, 0058, 0071 and 0088). `checks/claude_md.py` checks numbers and titles only.
  Either the check reads the headers, or the index drops the notes.
- ADR 0088 for `network/protocol` and `base/bridge`, which hold the learning
  messages and the Open PGL bridge; ADR 0078 away from `device/gpu` and
  `device/pipeline`.

`.claude/skills/architecture-review/SKILL.md`:

- "Physical realism comes before artistic controls. Non-physical controls
  were dropped on purpose." ADR 0087 supersedes ADR 0010 and takes the
  controls in.
- Question 4 asks about "tying the protocol version to the major version".
  ADR 0057 says the protocol has no version of its own, and ADR 0031 that a
  cluster runs one build.
- "the devices of remote render nodes": since ADR 0035 the coordinator node
  has no devices, local or remote.

Module READMEs: `src/contract/pass/README.md` does not list `learning.h`.

## 4. What is working well

- **The module graph.** `forge/modules.py` checks the group order, the
  modules kept apart and the test-only code, and a subagent's pass over
  every include found no dependency that runs the wrong way: nothing of `device` reaches
  the render frontend or `network`, and nothing of `network` or `coordinator`
  reaches `render` or `device`. The bridges include `base` alone.
- **The hot path is checked, not promised.** `RenderImageTile` is
  `[[clang::nonblocking]]` (`src/device/cpu/render.cc:90`), the build has
  `-Wfunction-effects`, and the one place that silences it is `Abort`
  (`include/umbra/base/core/safety.h:223`).
- **The fold cannot count a pass twice.** The double buffer of
  `ProductFilm`, the film grant and the ledger's four places make the loss of
  a render node at any moment a return of passes and nothing else. Close,
  silence, a malformed message and `kBye` all end in the same path.
- **The receive is resumable.** `Connection::Receive` keeps a partial message
  for the next call (`src/network/transport/connection.cc:23-27`), so the
  coordinator node's one receiving thread never waits on a slow render node,
  and each send has a thread of its own.
- **Wire decoding.** Counts are bounded by the bytes left, enums are
  range-checked, each kind has a payload limit, and fields are written one by
  one.
- **One build per cluster** (ADR 0031, 0057). The handshake compares builds,
  so the protocol carries no compatibility code. The cost is that a cluster
  upgrades all at once; penumbra's one image for both programs pays it.
- **A frame is one object.** `FrameInProgress` owns what a frame holds, and
  the count of commits decides when the host copies go
  (`src/render/frontend/session/frames_in_progress.h:22-55`).
- **Checkpoints.** The copy is made between two folds on the receiving
  thread, and a thread of its own writes it
  (`src/coordinator/run/checkpoints.h`).
- **The documents.** Every backticked path of `docs/architecture.md`, every
  owner path of `GLOSSARY.md`, every message kind and every number checked
  matches the code (a subagent's account, sampled by this review).

The path of one frame, with the ADR that governs each step:

1. Hydra syncs the prims into host copies, and the commit builds a change set
   of views into them (ADR 0012, 0013; `Session::StartFrame`,
   `include/umbra/render/frontend/session/session.h:368`).
2. Each device copies what changed into its own memory, on its own thread
   (ADR 0013; `frames_in_progress.cc:333`). The last one frees the host
   copies. A device with no room sits out (ADR 0036).
3. In a guided frame, the forked render node traces the learning rounds and
   the coordinator node trains the field (ADR 0088; finding 4).
4. The render node asks for zones, and the coordinator node's ledger hands
   them out, sized by the render node's rate and T (ADR 0088, 0040, 0035;
   `frame_passes.cc:344-347`).
5. A CPU thread takes an image tile through its passes in steps of 16; a GPU
   takes 256 image tiles at once (ADR 0088, 0071, 0092, 0003, 0086;
   `src/device/cpu/zone_render.cc`, `src/device/gpu/zone_steps.cc:137-140`).
6. When a film falls due, each device hands its film over and starts from
   zero, and the render node merges the films in the devices' order
   (ADR 0058, 0013; `include/umbra/contract/film/host_film.h:36-55`).
7. The render node says `kFilmReady`, is granted, and sends the header and
   the chunks between its small messages (ADR 0037, 0040;
   `src/network/service/frame_feeds.cc:575-592`).
8. The coordinator node folds each chunk into the second buffer, swaps at the
   last, and marks the passes folded (ADR 0058, 0043;
   `include/umbra/contract/film/product_film.h:31-50`).
9. The `write` thread denoises and writes the images while the next frame
   renders (ADR 0030, 0039, 0052, 0090; `src/coordinator/run/frame_write.cc:277`).

With a checkpoint (ADR 0026, 0090): every 15 minutes the receiving thread
copies each product film and its passes, and the `checkpoint` thread writes
the file (`src/coordinator/run/checkpoints.cc:83-103`). A resume makes that
film the current buffer and hands out the passes it lacks; a guided frame
learns again. With remote render nodes the path is the same one, since ADR
0037 leaves no other: a lost render node's held passes go back, and the film
that was arriving is dropped with the second buffer.

On question 4: no remote device exists any more. The coordinator node sees
render nodes, never devices (ADR 0035), and a local and a remote render node
differ in nothing but the learning phase (finding 4). What is hard to
reverse is what ADR 0057 names: the layout of the greeting and the mDNS
service type are one-way, since an old build must still be able to refuse a
new one.

## 5. Open questions

- Is a learning phase without the forked render node wanted (finding 4)? A
  farm whose coordinator nodes render nothing gets no path guiding today.
- Does a product's tail between NUMA nodes of one machine justify `Takers`
  (finding 11)? No measurement since ADR 0088 was found.
- How large is a guiding field for a production scene, and for how long are
  the fields of all four rounds kept on a render node? A subagent reports
  that each round's field stays for the whole frame.
- What does the coordinator node do with a render node that stays in the run
  and renders nothing (findings 1 and 9)? No code that acts on it was found.
- Is the fold of a NaN that a faulty render node sends meant to reach the
  image? Counts are clamped; means are not checked.
- The GPU backend (`wavefront.cu`, the module's ABI) and `apps/penumbra` were
  not read. The claims about the hot path are about the CPU device.
- Of 92 ADRs, 53 were read in their opening only. A contradiction inside the
  body of one of those would not be found by this review.

## 6. The questions of the brief

- **Module boundaries:** findings 10, 11 and 15, and *What is working well*
  (the module graph). No bridge was found to hold umbra's logic beyond the
  choices it pins, such as the codec of a movie; that part rests on a
  subagent's account.
- **Documents against code:** finding 3 and section 3.
- **The render path and concurrency:** the path of a frame in section 4, and
  findings 1, 6, 7, 8, 9 and 14.
- **The distributed design:** findings 1, 2, 4 and 13, and the note on
  question 4 in section 4.
- **Growth:** findings 2 and 5.
- **Simplification:** findings 11 and 12.
