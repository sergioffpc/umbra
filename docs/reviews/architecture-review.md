# Architecture review

Reviewed: commit `ba9d576c645d2984b32a621ede451daddc129cc0` of `develop`,
on 2026-12-07.

Checked against: `docs/architecture.md`, `GLOSSARY.md`, `CONTRIBUTING.md`,
`CLAUDE.md`, and the ADRs 0001 to 0056 of `docs/adr/`. Number 0011 is absent
from that range: issue #101 reserves it for the wavefront path tracer. ADRs
0028, 0029, 0033 and 0034 were read in their decisions and consequences, not
line by line; every other ADR was read whole.

How the findings were reached: the documents were read first, then the code.
Three subagents audited the module graph, the render node's concurrency and
the coordinator's protocol. A finding is *verified* only where this review
opened the code it cites; what rests on a subagent's account alone is
*suspected*. Nothing was built or run.

The review it replaces was of commit `8bf805a` (2026-12-01), before ADRs
0031 to 0056: its `Workers` device, its change sets on the wire and its two
frames in progress are gone, and with them the code of its findings 1 to 4
and 11. Where a finding below was also made there, it says so. Its findings
5 and 9 were not examined again, and its finding 10 only for the wording
section 3 lists.

## 1. Summary

The structure is sound: an acyclic module graph, a deep `Device` interface,
devices that render from their own memory, one code path for a local and a
cluster render. The risk is where a run starts, ends or fails:

1. A local render waits forever when its forked render node never joins:
   nothing watches the child (finding 1).
2. A frame whose write fails is reported as written, and a resumed run can
   skip it (finding 2).
3. A render node can free a film's buffers under the thread that is sending
   them, when its feeds stop (finding 3).

## 2. Findings

### The path the findings sit on

One frame, from the commit to its files, with the ADR that governs each step
and the findings that touch it.

| Step | Where | ADR | Findings |
| --- | --- | --- | --- |
| The coordinator opens the stage, reserves two films per product, digests the layers, then starts accepting render nodes | `src/coordinator/coordinator.cc:2701-2735` | 0035, 0037 | 1, 9 |
| A render node connects, proves the token, receives `kRun`, opens the stage and joins with its identity | `src/cluster/tcp_transport.cc:91-117`, `src/coordinator/members.cc:140-160` | 0031, 0037, 0038 | 1, 7, 11 |
| The render node syncs N+1 while N renders, and commits it on every device once announced; the commit blocks until every device has committed, so no sync overlaps a commit | `src/delegate/session.cc:703-713`, `src/delegate/frame_render.cc:633-642` | 0013, 0036 | 5, 6 |
| Each device takes batches from its product's counter, fed by the coordinator's blocks, and renders rows on the hot path | `src/delegate/render_pass.cc:323`, `src/remote/render_node.cc:135-145`, `src/device/cpu/render.cc:87-88` | 0003, 0021 | 14 |
| Every T the devices hand their films over; the films' thread merges them and sends the partial film once the coordinator lets it | `src/remote/render_node.cc:645-653`, `src/device/product_passes.cc:17-25` | 0037, 0040 | 3 |
| The coordinator folds each chunk into the product's second film, and swaps | `include/umbra/coordinator/film_fold.h:124-129`, `src/coordinator/coordinator.cc:981` | 0035, 0036 | 10 |
| Frame N is denoised and written on a thread of its own while N+1 renders, then reported | `src/coordinator/coordinator.cc:1976-1995`, `:2037-2050`, `:2377-2404` | 0023, 0036 | 2, 4 |
| With a checkpoint: the periodic one is copied between two folds once the frame before is written; a resume refuses another build and starts at the checkpoint's frame | `src/coordinator/coordinator.cc:866-871`, `src/resume/resume.cc:382-391`, `:403-424` | 0026, 0039 | 2, 11 |
| With remote render nodes: the same path; a render node lost returns its passes to the ledger, and heartbeats cross every second | `src/coordinator/coordinator.cc:1178-1191`, `src/coordinator/members.cc:341-352` | 0024, 0037 | 4, 7 |

### 1. A local render waits forever when its forked render node never joins

- **Severity:** high. **Status:** verified for the code path; the trigger's
  timing is suspected, not reproduced.
- **Evidence:**
  - The forked child connects once. When that fails it logs at debug and
    exits: `apps/umbra/commands/join.cc:464-470`, "cannot join the
    coordinator at {}: {}", then `return kExitFailure;`.
  - Its connection waits 5 s for the welcome:
    `src/cluster/tcp_transport.cc:102`, `kHandshakeTimeout{5000}` at
    `include/umbra/cluster/transport.h:76`.
  - The coordinator starts accepting only when `Members` is built
    (`src/coordinator/members.cc:105`), after it has opened the stage with
    its payloads, reserved the films, digested every layer and read the
    checkpoint: `src/coordinator/coordinator.cc:2701-2735`.
  - A render node lost before it joined is forgotten, with a warning:
    `src/coordinator/members.cc:204-206`. The run is abandoned only when an
    *accepted* render node goes: `src/coordinator/coordinator.cc:1182-1189`.
  - The parent calls `waitpid` only to reap or kill the child at the end:
    `apps/umbra/commands/render.cc:284`, `:309`. The code names the class of
    failure itself at `apps/umbra/commands/render.cc:674-676`: "which the
    coordinator would otherwise wait on forever for a render node that never
    joins".
  - `docs/architecture.md`, *A render*: "a child that dies is a render node
    lost". That holds only once it has been accepted.
- **Why it matters:** `umbra render scene.usda` without `--cluster` has one
  render node. If the child exits before it is accepted, for a handshake
  that timed out, a device it cannot create or a library that fails to
  initialize, the coordinator shows no error and never ends. The 5 s timeout
  makes this likely on a stage that takes longer than that to open and
  digest on the coordinator, which is every production stage: the child is
  ready to connect while the parent still composes the stage.
- **Proposed change:** have the coordinator watch its child (a `waitpid`
  with `WNOHANG` each round, or SIGCHLD into the `RunControl`) and fail the
  run, without a cluster, when the child is gone and no render node is
  accepted or joining. Start accepting before the stage opens, so the
  welcome does not wait on it. Log the child's failure to connect at
  warning. Two-way door.
- **Since the last review:** the class stands since the review of commit
  `8bf805a`, whose finding 6 was a coordinator's wait that nothing ends. The
  code it named is gone; this wait is new.

### 2. A frame whose write fails is reported as written, and a resume can skip it

- **Severity:** high. **Status:** verified.
- **Evidence:**
  - The write's thread keeps its error, then frees every product's films
    and says it is done: `src/coordinator/coordinator.cc:2043-2044`
    (`result_ = std::unexpected(finished.error()); return;`), then
    `:1991-1993` (`release_.FreeAll(); ... done_.store(true, ...)`).
  - The report of the frame looks only at `IsDone()`, never at the result:
    `src/coordinator/coordinator.cc:2381-2383`, then `:2400-2401` calls
    `frame_ended`, which writes `stats.<frame>.json`
    (`apps/umbra/commands/render.cc:638-645`).
  - The error is read only after the *next* frame has rendered whole:
    `src/coordinator/coordinator.cc:2184-2191`.
  - Meanwhile the periodic checkpoint is allowed as soon as the films are
    free: `src/coordinator/coordinator.cc:866-871`
    (`!previous_->IsAllFree()`), and it holds the next frame alone. A resume
    starts at the checkpoint's frame: `src/resume/resume.cc:403-424`.
  - ADR 0026, *The checkpoint of a distributed render*: "each frame is in
    its files or in the checkpoint, never half in each". ADR 0056: "A frame
    whose stats file is there was written in full".
- **Why it matters:** a disk that fills, or a network mount that drops,
  while frame N is written gives this sequence: N+1 renders to its end, its
  render wasted; N's stats file appears; a checkpoint of N+1 replaces the
  one that held N; the run fails. The same command then resumes at N+1 and
  completes with exit status 0 and no file for N. penumbra reads the stats
  file as proof that the frame is done. `umbra encode` catches the gap only
  when N is not the last frame of a sequence.
- **Proposed change:** treat a failed write as the frame's failure at once.
  Read the write's result in `SettleReport`, do not report the frame, do not
  free the films it did not write, stop handing out passes and fail the run
  with the films of N still checkpointed. Give `FilmRelease` a third state,
  failed, so that `CheckpointIfDue` cannot move past N. Two-way door.

### 3. A partial film in flight outlives its buffers when the feeds stop

- **Severity:** high. **Status:** verified by reading; it depends on timing
  and was not reproduced.
- **Evidence:**
  - `FrameFeeds::Stop` sets `stopped_` and notifies, and does not wait for
    the films' thread: `src/remote/render_node.cc:403-415`.
  - With `stopped_` set, the wait for a film in flight ends at once, even
    when one is being sent: `src/remote/render_node.cc:565-572`.
  - That wait is what the render pass relies on before it destroys the
    product's partial films and buffers:
    `src/delegate/render_pass.cc:347`,
    `~Prepared() { product_passes->Finished(index); }`.
  - The films' thread sends outside `FrameFeeds`' lock, holding
    `PartialFilms::mutex_` and reading the planes in place
    (`src/device/product_passes.cc:17-25`), then uses the pointer again:
    `src/remote/render_node.cc:646`, `:652`
    (`granted->films->HandedOver()`).
  - The run's end does exactly this: `feeds_->Stop();` then
    `rendering_.reset();` at `src/remote/render_node.cc:1471-1478`.
- **Why it matters:** when a run ends while a film goes out, on a
  coordinator lost or silent, the frame's thread destroys `PartialFilms`,
  its locked mutex and the buffers under the sender. That is a
  use-after-free on a `umbra join` process meant to live from one
  coordinator to the next. Finding 4 makes the window wider, since it ends
  runs while render nodes are busy.
- **Proposed change:** make the product's last wait unconditional: wait for
  `due` to leave `kSending` whatever `stopped_` says, since a closed
  connection ends the send promptly. Or have `Stop` join the films' thread
  before it returns. Two-way door.

### 4. The coordinator's heartbeat stops whenever its thread blocks

- **Severity:** medium. **Status:** verified for the mechanism; what the
  render nodes then lose is inferred from it.
- **Evidence:**
  - Heartbeats leave only from `Members::Next`, on the thread that runs the
    render: `src/coordinator/members.cc:152`, `:341-352`. No other thread of
    `src/coordinator` sends one.
  - After the last frame that thread joins the write:
    `src/coordinator/coordinator.cc:2201`, `:2535`, `:2026`.
  - A render node holds its coordinator lost after 5 s of silence:
    `src/remote/render_node.cc:1001`, `:1017-1030`; `kSilence{5}` at
    `include/umbra/remote/liveness.h:71`.
  - `include/umbra/remote/liveness.h:15-17` says each end beats "from a
    thread of its own, whatever else it is doing". The render node does
    (`src/remote/render_node.cc:1665`); the coordinator does not.
- **Why it matters:** on every run whose last frame takes more than 5 s to
  denoise and write, each render node warns "Lost the coordinator: it was
  silent for 5 s", ends its run as lost and never receives `kEnd`. A render
  node sends a frame's figures on the next `kFrame` or on `kEnd`
  (`docs/architecture.md`, *Figures*), so the last frame's never arrive:
  the `stats.<frame>.json` of a one-frame render then holds no render node's
  figures, and its per-node hints are not evaluated. Any later code that blocks the coordinator's thread, such as a
  slow stats file on a network mount, fails render nodes mid-run.
- **Proposed change:** send the coordinator's heartbeats from a thread of
  its own, as `liveness.h` says, through the same send watch. Two-way door.

### 5. A GPU commit that fails skips the wait its uploads need

- **Severity:** medium. **Status:** verified for the code; the consequence
  is suspected and depends on the driver.
- **Evidence:**
  - The only wait for the stream is the last link of a chain that an error
    skips: `src/device/gpu/backend/device.cc:361-376`.
  - The uploads are queued from views of the host copies, and the code says
    what that needs: `src/device/gpu/backend/held.h:48-50`, "The upload is
    queued; the caller waits for the stream before the views of `primvar`
    end."
  - A device whose commit failed still counts as committed
    (`src/delegate/frame_render.cc:633-641`), after which the frame frees
    the host copies (`src/delegate/frames_in_progress.cc:286-294`).
- **Why it matters:** "a host copy lives until every device has committed"
  (ADR 0013) is kept only when the commit succeeds. On an error the GPU may
  still read host memory that the frame has freed.
- **Proposed change:** wait for the stream on both branches of
  `UploadAndBuild` before `Commit` returns. Two-way door.

### 6. No device can sit a frame out, and a frame no device fits would hang

- **Severity:** medium. **Status:** verified that no device returns the
  code; the hang is suspected.
- **Evidence:**
  - `kResourceExhausted` appears in `src/`, `include/` and `apps/` only
    where it is declared and consumed: `include/umbra/core/error.h:39`,
    `src/delegate/frame_render.cc:635`,
    `src/delegate/frames_in_progress.cc:257`. No device produces it.
  - Every failure of the GPU module becomes one code:
    `src/device/gpu/module.cc:100-107`, `ErrorCode::kUnavailable`.
  - ADR 0036, *A device the frame does not fit sits it out*, and
    `docs/architecture.md`, *Frames one after another*, describe it as
    built.
  - A render node asks for passes only while it holds fewer than the devices
    that fit: `src/remote/render_node.cc:466-470`.
- **Why it matters:** a GPU that runs out of memory at a commit fails the
  render node, which leaves, where the documents promise that the other
  devices render the frame. And once a device does report it, a frame that
  fits no device of any render node asks for no pass, while heartbeats keep
  every render node alive: the run would wait without a word.
- **Proposed change:** map CUDA's and Embree's out-of-memory errors to
  `kResourceExhausted` at the bridges, cover it with a test on a device that
  refuses, and have the coordinator fail a frame that no device of the run
  fits. Two-way door.

### 7. One malformed message from an accepted render node ends the run

- **Severity:** medium. **Status:** verified for `kCommitted`; the other
  message kinds are a subagent's account.
- **Evidence:**
  - `src/coordinator/coordinator.cc:1076-1080`: a `kCommitted` that does not
    decode returns `std::unexpected(Lost(...))`, the run's error.
    `include/umbra/coordinator/coordinator.h:380-382` documents it: the run
    fails when "an accepted render node sends a malformed message or a film
    that does not fit its product".
  - `fuzz/` holds two targets, the mDNS records and the framing and
    handshake of a connection. Neither includes a header of `remote`, so the
    decoders of `src/remote/protocol.cc` have no target.
  - `CONTRIBUTING.md`, *Fuzz targets*: "The two parsers of bytes from the
    network". `docs/architecture.md`, *Safety*, lists the "change sets of a
    cluster's connections" among what is fuzzed; no change set has crossed a
    connection since ADR 0035.
- **Why it matters:** a render node lost costs its passes; a render node
  that sends one bad payload costs the whole run, with no checkpoint written
  at that moment. In a cluster without a token (ADR 0038) any machine on
  the network can be that render node. The decoders that read those bytes
  are the third parser of network bytes, and the one without a fuzz target.
- **Proposed change:** treat a message that does not decode as that render
  node's loss: close it, return its passes, warn. Add a fuzz target over the
  `Read*` functions of `protocol.h`, and correct the two documents. Two-way
  door.

### 8. The rules that turn render settings into products are written twice

- **Severity:** medium. **Status:** verified.
- **Evidence:**
  - `src/coordinator/products.cc:4-6` converts "by the render delegate's
    rules (src/delegate/commit_products.cc)", in its own code. The same
    check and message stand in both:
    `src/coordinator/products.cc:54-59` and
    `src/delegate/commit_products.cc:163-168`. The default of 64 samples has
    two sources: `src/delegate/commit_products.cc:132` and
    `src/coordinator/products.cc:79`.
  - The test the architecture names compares the delegate's commit with the
    reader's raw prim, and repeats the precedence rule itself:
    `tests/delegate/render_settings_reader_test.cc:145-151`. No test
    includes `umbra/coordinator/products.h`.
  - ADR 0035: "Both convert them by the same rules, which the render module
    owns". The leaf helpers are shared; the rules are not.
- **Why it matters:** the coordinator's film and a render node's must agree
  plane for plane. A mismatch shows at run time as a film of the wrong size,
  which ends the run (finding 7). The 0.9.0 and 0.11.0 milestones add render
  vars that each touch these rules: primvar vars (#550), Cryptomatte (#574),
  variance (#616), motion vectors (#599). ADR 0052 adds `umbra:` options per
  var. Each lands in two places and in a test's third copy.
- **Proposed change:** move the conversion into `render` as one function
  from a plain settings prim to `RenderProduct`s, and give it two adapters:
  the delegate's Hydra prim and `ext::usd`'s reader. The seam is real, since
  two adapters exist. Two-way door.

### 9. The coordinator keeps a composed stage for the whole run

- **Severity:** medium. **Status:** verified.
- **Evidence:**
  - `src/coordinator/coordinator.cc:2701` opens the stage through
    `Scene::Open`, whose `OpenStage` loads payloads by default
    (`include/umbra/ext/usd/stage.h:52-53`). The `Run` keeps it and reads
    the settings from it at every frame:
    `src/coordinator/coordinator.cc:2210-2212`.
  - The app has already opened the same stage without payloads for the
    plan: `src/delegate/session.cc:733-737`. The forked render node opens it
    a third time.
  - GLOSSARY, *Coordinator*: "holds no scene". It holds no render data, but
    it holds a composed `UsdStage`.
- **Why it matters:** on a large stage a local render composes it twice
  with payloads, in two processes, and the coordinator keeps its copy
  resident while the render node needs the memory. Its composition is also
  what delays the accept of finding 1. ADR 0035 rejected shipping change
  sets partly because "a scene too large for one machine's memory cannot
  render at all".
- **Proposed change:** have the coordinator read every frame's settings and
  the layers' digests up front, with payloads loaded only for the prims the
  settings need, as `ReadRenderPlan` does, then drop the stage. Whether the
  identity can be computed without loading payloads is an open question
  (section 5). Two-way door.
- **Since the last review:** finding 7 of the review of commit `8bf805a`
  was a coordinator holding the stage three times. ADR 0035 removed that
  copy; the composed stage is what remains of it.

### 10. A film is planes of floats folded float by float; the decided vars are not

- **Severity:** medium. **Status:** verified for the interface; the strain
  is a reading of ADRs not yet built.
- **Evidence:**
  - `include/umbra/coordinator/film_fold.h:124-129`: a fold takes "`bytes`
    of float32 means" and fails when a chunk "splits a float".
    `docs/architecture.md`, *The fold, double-buffered*: "Each chunk folds
    ... float by float".
  - ADR 0043 keeps, per pixel, K pairs of an ID and its coverage and folds
    them by matching IDs and keeping the K highest. ADR 0051 folds deep
    entries the same way. ADR 0044 replaces one count of passes per film
    with a count per pixel, and sends a mask with the blocks.
  - `src/coordinator/coordinator.cc:474` reserves two films per product for
    the run; ADR 0052 lifts the limit of four channels per var.
- **Why it matters:** the fold, the partial films' chunks, the checkpoint's
  parts and the display all assume that any float of a film is a mean that
  folds alone. Ranked entries fold per pixel across several floats, so a
  chunk boundary must not split a pixel's entries, and per-pixel counts
  change the weight of every fold. Cryptomatte (#574) is in 0.11.0 and
  variance (#616) in 0.9.0. The coordinator's memory also grows: two films
  of every channel per product, where 16 wavelength bands or 6 Cryptomatte
  pairs multiply a var.
- **Proposed change:** before #574, give each var of a film a fold kind
  (mean, ranked entries) in `render`'s layout, and have chunks end on a
  pixel of a var. Decide then whether the weight is per film or per pixel,
  since ADR 0044 needs the second. One-way door once checkpoints of the new
  layout exist; cheap now.

### 11. The protocol version has three rules, and what really is frozen is not listed

- **Severity:** medium. **Status:** verified.
- **Evidence:**
  - ADR 0031: "The protocol's version stays 1". ADR 0038: "The exchange
    adds three messages to the handshake, so the protocol version is 3".
    ADR 0040: "the field changes the protocol without a new version".
  - `include/umbra/cluster/message.h:33-42`: "the version still changes
    when no message of a run crosses unchanged", and `kProtocolVersion = 3`.
    `CONTRIBUTING.md`, *Compatibility policy*, says it is 2.
  - What cannot change is the greeting:
    `include/umbra/cluster/connection.h:47-56`, "their layout must stay the
    same in every build for two builds to refuse each other".
  - A checkpoint carries no format version; a resume demands the same
    version and commit: `src/resume/resume.cc:382-391`.
  - `umbra render --dry-run` prints an object with no version field, which
    penumbra reads: `apps/umbra/commands/render.cc:453-461`.
- **Why it matters:** the version is no longer tied to the major version
  (ADR 0031 rejected that rule), so the protocol costs no release. What it
  costs instead is that every machine of a cluster, and every resume, needs
  the same commit: a patch release cannot resume a suspended run, which
  penumbra works around by pinning a job's image. With three statements of
  when the number moves, nobody can tell whether a change needs a bump, and
  discovery filters on it (`proto` in the TXT record). The formats that do
  outlive a build are few and unlisted: the greeting's layout, the mDNS
  service type and TXT keys, the run directory's file names, the stats
  schema, and the dry-run line that penumbra, of another process, parses.
- **Proposed change:** one ADR that supersedes the three statements: either
  the version is frozen and only the build decides, or it names the rule in
  `message.h`. List the frozen formats in `docs/architecture.md`, and give
  the dry-run line a `schema` field as the stats file has. The greeting's
  layout and the mDNS names are one-way doors already; the rest is two-way.

### 12. An exception can cross into modules built without them

- **Severity:** low. **Status:** verified.
- **Evidence:**
  - The delegate catches at its edge only around the sync:
    `src/delegate/session.cc:654-661`. `ReadRenderPlan` calls OpenUSD with
    no `try` (`src/delegate/session.cc:733-759`) and is called from
    `apps/umbra`, which is built without exceptions.
  - `src/core/cpu_topology.cc:218-220` iterates a
    `fs::directory_iterator` in a range-for: its constructor takes the
    `error_code`, its increment throws.
  - `apps/umbra/commands/render.cc:657` calls the throwing overload of
    `std::filesystem::absolute`.
  - ADR 0017: the delegate "catches every exception at its edge". ADR 0032,
    rule 2: "no exception enters umbra's code".
- **Why it matters:** in a module built with `-fno-exceptions` an exception
  ends in `std::terminate`, not in an `Error` the caller reports once.
- **Proposed change:** wrap each public function of the delegate in the
  same catch as the sync, and use the `error_code` overloads in the two
  other places. Two-way door.

### 13. A module sees more headers than its dependencies, and one edge is drawn backwards

- **Severity:** low. **Status:** verified.
- **Evidence:**
  - `cmake/UmbraModules.cmake:112` links every dependency `PUBLIC`, so a
    module sees the headers of its dependencies' dependencies.
    `docs/architecture.md`, *Level 1*: each module "sees only the headers
    of the modules it depends on".
  - `forge/modules.py:31-42` checks cycles and one rule, the coordinator's
    apartness.
  - `delegate` depends on `remote`: `src/delegate/CMakeLists.txt:72`,
    `include/umbra/delegate/node_stage.h:34`. The diagram of
    `docs/architecture.md`, *Level 1*, draws `remote` driving the devices
    "through delegate".
- **Why it matters:** the rules the documents state (no OpenUSD type below
  the delegate, `device` on no bridge) hold today, as a grep shows, by
  review alone. The renderer depending on the network service is the edge a
  reader least expects.
- **Proposed change:** add to `APART` the rules the documents already
  state. Move the 70-line adapter `SessionStage`
  (`src/delegate/node_stage.cc:40-108`) to `apps/umbra`, which wires both
  modules already, so that `delegate` no longer depends on `remote`.
  Two-way door.
- **Since the last review:** that the rule on who includes what is kept by
  review alone stands since the review of commit `8bf805a` (its finding 8).
  ADR 0032 has since replaced the rule it found broken with one the code
  keeps.

### 14. Between two batches a device takes a lock every device shares, and may send on the socket

- **Severity:** low. **Status:** verified for the code; the cost is
  suspected, not measured.
- **Evidence:**
  - After every batch each device takes the render node's one lock:
    `src/remote/render_node.cc:435-437`.
  - A device's take can post a block request, and a post sends on the
    caller's thread when no film is going:
    `src/remote/render_node.cc:464-478`, `src/remote/outbox.cc:30-39`.
  - `include/umbra/device/host_film.h:66`: "The devices never wait for the
    host".
- **Why it matters:** ADR 0003 allows locks between batches, so no rule is
  broken. But the claim that devices never wait is no longer true on a
  render node, and a send that stalls holds a device's thread, on a CPU
  device inside its arena.
- **Proposed change:** post requests to the outbox's thread rather than
  sending from the device's, and measure the lock under `forge bench`
  before changing it. Two-way door.

### 15. Mechanisms left over from superseded designs

- **Severity:** low. **Status:** verified, each at the lines cited.
- **Evidence and proposed change**, each a two-way door:
  - `BlockFeed` measures its devices' rate and asks for blocks
    (`include/umbra/remote/blocks.h:112-122`,
    `src/remote/blocks.cc:245-267`), but production gives it a requester
    that does nothing (`src/remote/render_node.cc:145`), since the
    coordinator sizes blocks (ADR 0040) and `FrameFeeds` asks. Remove the
    requester and the rate.
  - `render::MergeStatistics` and `render::MergeOf`
    (`include/umbra/render/frame_statistics.h:339`,
    `src/render/report_json.cc:169`) have no caller: no render node merges
    into render buffers since ADR 0035. GLOSSARY, *Phase*, still lists the
    merge.
  - A checkpoint may hold two frames in progress
    (`src/resume/resume.cc:413-416`), which ADR 0036 ended; the coordinator
    writes one (`src/coordinator/coordinator.cc:871`).
  - `ConnectionRole` has one value
    (`include/umbra/cluster/connection.h:57-62`). It must stay on the wire;
    the enum and its name function need not.
  - `RunRequest::writing` has no production user
    (`apps/umbra/commands/render.cc:662`).
  - `device::PassCounter` serves two users through disjoint halves: the
    coordinator's ledger uses its count
    (`include/umbra/coordinator/pass_ledger.h`), a device its fed batch loop
    (`src/delegate/render_pass.cc:323`). Two types would each be simpler.
  - `include/umbra/coordinator/` publishes nine headers; production code
    outside the module includes two, `coordinator.h` and `frame_report.h`
    (`apps/umbra/commands/render.cc`, `apps/umbra/stats_report.h`). The rest
    are public for the tests' sake, as is `cluster`'s in-memory transport,
    which no production code includes.
  - The OSL and OpenVDB bridges are still used only to initialize the
    libraries and list a batch width (`apps/umbra/commands/command.cc`,
    `apps/umbra/devices.cc`). This stands since the review of commit
    `8bf805a` (its finding 12); it is a decision ahead of its code, which
    the release image carries meanwhile.

### 16. Three bridges hold decisions that are umbra's

- **Severity:** low. **Status:** verified at the lines cited; the wider
  account of each bridge is a subagent's.
- **Evidence:**
  - `include/umbra/ext/mdns/records.h:93` fixes umbra's service type,
    `_umbra._tcp.local.`, in the bridge.
  - `src/ext/usd/render_settings.cc:68-70` names `umbra:samplesPerPixel`,
    and `:244-248` words a command-line error ("give --settings, or
    author...").
  - `src/ext/oiio/oiio.cc:222-240` and `:612-627` are the same
    write-then-rename twice.
  - ADR 0017: "A bridge decides nothing about how umbra renders."
- **Why it matters:** `discovery`, `render` and `resume` are where a reader
  looks for these decisions. Each is small; together they are how the OIDN
  and USD bridges once grew into what ADR 0017 undid.
- **Proposed change:** pass the service type, the attribute's name and the
  wording in from the module that owns them, and keep one rename. Two-way
  door.
- **Since the last review:** bridges that hold umbra's logic stand since
  the review of commit `8bf805a` (its finding 8), in other bridges than the
  ones it named.

## 3. Documents to update

- **`docs/architecture.md`, section 1 and 4:** the quality goals cite ADR
  0009, which ADR 0041 supersedes. Say that linking is decided and not
  built, and cite 0041.
- **`docs/architecture.md`, *Level 1* diagram:** draw `delegate` depending
  on `remote` (finding 13), and correct "sees only the headers of the
  modules it depends on".
- **`docs/architecture.md`, *A render*:** "a test holds what it reads equal
  to what the delegate commits" covers the reader, not the coordinator's
  conversion (finding 8). "A child that dies is a render node lost" holds
  only once accepted (finding 1).
- **`docs/architecture.md`, *Resuming a run*:** the cut of a block at a gap
  is cited to `include/umbra/device/pass_counter.h`; the ledger that uses it
  is `include/umbra/coordinator/pass_ledger.h`.
- **`docs/architecture.md`, *Frames one after another*, and ADR 0036:**
  mark "sits the frame out" as decided and not built (finding 6). ADR 0036
  also cites `delegate::FrameCommit::kWhenAsked`, which does not exist.
- **`docs/architecture.md`, *The hot path*:** it says a device's functions
  are nonblocking "Within a batch of sample passes, from its first pixel to
  its last". ADR 0003 now draws the hot path at the row, and the code marks
  the row (`src/device/cpu/render.cc:87-88`). The review of commit `8bf805a`
  raised the gap (its finding 10); the ADR was revised, this section was
  not.
- **`docs/architecture.md`, *Safety*, and `CONTRIBUTING.md`, *Fuzz
  targets*:** drop "change sets", and count three parsers (finding 7).
- **`docs/architecture.md`, section 7:** the penumbra image's arm64 build
  runs under QEMU, against ADR 0029's "Neither the images nor the CI use
  QEMU". Revise ADR 0029 to exempt an image that compiles nothing.
- **`CONTRIBUTING.md`, *Compatibility policy*:** `kProtocolVersion` is 3,
  not 2. Propose a superseding ADR for ADRs 0031, 0038 and 0040 on when the
  version moves (finding 11).
- **ADR 0013:** "When a commit fails on any device ... the render stops",
  and its rejected option "A device dropped from the render when its commit
  fails", are overtaken by ADR 0036 without a note in either header.
- **ADR 0025:** "A worker's hints are decided and not built" is overtaken:
  the coordinator evaluates the rules on each render node's figures
  (`docs/architecture.md`, *Figures*). Add the revision note.
- **ADR 0032:** its table "lists the modules there are today" without
  `coordinator`, `render` and `resume`'s present role, gives `delegate` the
  denoise and `Display`, and describes `remote` as "the coordinator's
  workers as a device". Note that ADR 0035 revises it.
- **ADRs 0041 and 0045:** both say what "the Scene" holds, a term ADR 0012
  removed and GLOSSARY avoids. Say render data.
- **ADRs 0041 to 0052:** each decides something not built. Only some say
  so. Add the line ADRs 0007, 0008 and 0013 use: decided and not built.
- **ADR 0011:** absent; issue #101 will record it. Until then the documents
  cite no decision for the integrator's structure.
- **GLOSSARY, *Phase*:** drop the merge (finding 15). **GLOSSARY,
  *Coordinator*:** "holds no scene" needs finding 9 settled.
- **`include/umbra/remote/liveness.h:15-17`:** true of one end only
  (finding 4). **`include/umbra/device/host_film.h:66`:** finding 14.
- **`src/cluster/README.md`, `src/remote/README.md`,
  `include/umbra/remote/blocks.h`:** a subagent reports text of the two
  connections and of `kBlockTime`, from before ADRs 0037 and 0040
  (*suspected*).

## 4. What is working well

- **The `Device` interface is deep.** Four methods, `name`, `Commit`,
  `last_commit` and `Render` (`include/umbra/device/device.h`), hide Embree,
  CUDA and OptiX. More device kinds fit behind it unchanged.
- **There is no remote device any more, and nothing of one is left in the
  interface.** Since ADRs 0035 and 0037 a render node is a process, not a
  `Device`: the rest of umbra sees devices of one machine only, and the
  network is the coordinator's and `remote`'s alone. The seam between a
  render node's service and its renderer, `remote::NodeStage`, is real: one
  adapter over the session, and the tests' fakes.
- **A device renders from its own memory.** A subagent compared every span
  of `render_data.h` with the CPU device's copies and found each deep-copied
  (*suspected*, not re-read here). The commit blocks the host until every
  device has committed (`src/delegate/session.cc:710-711`), so the next sync
  never overlaps a commit.
- **The hot path is marked where ADR 0003 draws it.** The row is
  `[[clang::nonblocking]]` (`src/device/cpu/render.cc:87-88`), and no code
  disables the check.
- **One shape for a local and a cluster render.** The fork, the loopback and
  the one connection make a laptop exercise what a cluster runs. Findings 1
  to 4 are all at the ends of that one path, so each fix lands once.
- **The coordinator links no Hydra and no device backend**, and a lint keeps
  it so. No header of `core`, `device`, `render`, `resume`, `cluster`,
  `remote`, `coordinator` or `discovery` includes OpenUSD.
- **Losses are accounted for.** A pass is held in the ledger until a film
  holding it has folded, and the double buffer makes a film dropped halfway
  cost nothing. A subagent found the lock orders of the render node
  consistent and every message bounded before it allocates (*suspected*).
- **The protocol is internal to a build.** Adding a field, as ADR 0040 did,
  costs no release.

## 5. Open questions

- Does the coordinator need payloads loaded to compute the stage's identity,
  or do the layers a render node uses follow from the unloaded stage
  (finding 9)?
- How long does the coordinator take to reach its accept on a production
  stage, against the child's 5 s (finding 1)? A measurement settles how
  often the hang occurs today.
- Is the film's weight per film or per pixel once adaptive sampling lands
  (ADR 0044), and does a checkpoint written before that still resume
  (finding 10)?
- Should a patch release resume a checkpoint? ADR 0031 says no build may
  share a film with another; a rule narrower than "same commit" would need
  the "render revision" that ADR rejected.
- The integrator is a placeholder. The wavefront path tracer (#100, #102)
  will add queues and per-thread scratch memory to every device; whether
  the commit's figures and the "frame does not fit" check cover that memory
  cannot be settled before ADR 0011 exists.
- ADR 0054 rejects clusters as tasks "for now" because one thread of the
  coordinator folds every film. Whether that thread, which also sends the
  heartbeats (finding 4), is the limit of a cluster's size has no
  measurement in the repository.
