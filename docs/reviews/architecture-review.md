# Architecture review

Reviewed: commit `216d0f96ed9edab4ac024a175ecd1ebde96e5527` of `develop`,
on 2026-12-20.

Checked against:

- `docs/architecture.md`;
- `GLOSSARY.md`;
- the ADRs of `docs/adr/`, 0001 to 0079, with no number absent;
- `CONTRIBUTING.md` and `CLAUDE.md`.

The review also read the open issues and pull requests, and `git log` of
`develop` since 2026-11-15. Each finding is marked *verified*: the cited
code was read for this review, and every `file:line` was opened again
before the report was finished.

## 1. Summary

umbra is in good health: the layers of ADR 0075 hold, every pass is counted
once, and no lock order deadlocks. The three findings that matter most:

1. One stalled send on the coordinator node silences it to every render
   node, so one bad peer can end a whole cluster's run (finding 1).
2. A film's pass ranges are trusted as its sender states them, so a
   malformed film costs other render nodes, not its sender (finding 2).
3. The proof of the layers, `forge lint --only modules`, sees link edges
   alone: an undeclared `#include` and the GPU module's edges pass unseen
   (finding 4).

## 2. Findings

### 1. One stalled send silences the coordinator node to every render node

- **Severity:** high. **Verified.**
- **Issue:** #1147.
- **Evidence:**
  - One mutex serialises every send of the coordinator node, to any render
    node, for the whole send: `src/coordinator/run/members.h:322`
    (`std::mutex wire_mutex_`, "Held through each whole send, the
    coordinator node's and the heartbeat's") and
    `src/coordinator/run/members.cc:506`.
  - The heartbeat thread sends through the same path
    (`src/coordinator/run/members.cc:489`, `SendEmpty`), so it waits for
    that mutex too.
  - The watchdog closes a stalled send only once it has made no progress
    for more than `kSilence`: `src/coordinator/run/members.cc:553` and
    `include/umbra/network/protocol/liveness.h:100`.
  - A render node holds its coordinator node lost after more than the same
    `kSilence` (`include/umbra/network/protocol/liveness.h:77`, 5 s) with
    no message: `src/network/service/frame_service.cc:196-208`.
  - `docs/architecture.md`, *Level 2: a coordinator node and its render
    nodes* (line 669): "A send to it makes no progress for 5 s. A watchdog
    thread of the coordinator node watches the sends."
- **Why it matters:** `liveness.h` names the case it guards against: a peer
  "heard and yet read nothing", whose socket buffers fill. A send to that
  render node blocks while it holds `wire_mutex_`. No heartbeat and no
  block reaches any other render node until the watchdog acts, after more
  than 5 s. The last heartbeat to the others went up to 1 s before the
  stall began. So each of them hears nothing for more than `kSilence`,
  warns "Lost the coordinator node", and leaves the run. The forked render
  node of `umbra render` ends with it, and the run is abandoned to its
  checkpoint. One faulty render node ends a cluster's run, which is the
  failure the watchdog is there to contain.
- **Proposed change:** let each connection have its own send lock, so a
  stalled send to one render node blocks no send to another. The main
  thread must then not block on one connection either: post sends to a
  per-connection outbox, as the render node's `Outbox` already does. A
  smaller step lowers the watchdog's threshold well under `kSilence` minus
  `kHeartbeatInterval`. Either is a two-way door: no format changes.
- **Since the last review:** the coordinator node's heartbeat failing to
  reach render nodes stands since the review of commit `ba9d576c` (its
  finding 4). The heartbeat now has a thread of its own, as that review
  proposed, but it shares the lock of every other send.

### 2. A film's pass ranges are trusted as its sender states them

- **Severity:** medium. **Verified.**
- **Issue:** #1148.
- **Evidence:**
  - `FramePasses::Begin` checks only that the ranges end within the
    product's passes: `src/coordinator/run/frame_passes.cc:441-451`.
  - `ProductFilm::Begin` checks the grant, the float count, and that no
    pass is folded already: `src/contract/film/product_film.cc:196-215`.
  - `PassLedger::Folded` drops the folded ranges from what the sender holds
    and ignores any pass the sender did not hold:
    `src/contract/pass/pass_ledger.cc:65-75`.
  - Decoding the ranges inserts each one into a sorted vector
    (`src/network/protocol/protocol.cc:156`,
    `src/contract/film/pass_ranges.cc:90`). Ranges sent in descending order
    cost a quadratic number of moves, up to about 131,000 ranges in a
    1 MiB payload, on the coordinator node's only render thread.
  - `docs/architecture.md`, *Level 2: a coordinator node and its render
    nodes* (lines 660, 674): "A render node holds a pass until one of its
    films that holds the pass has folded", and "A malformed message costs
    its sender, not the run."
- **Why it matters:** a film whose header names passes another render node
  holds folds, and the product may count as done. The honest render node's
  next film then fails with "passes folded already", and that render node
  is lost. Its count plane also skews the pixels it claims. An honest
  render node of the same build does not send such a film. But a cluster
  token proves membership, not correctness. The rule the document states
  does not hold.
- **Proposed change:** in `FramePasses::Begin`, refuse a film whose ranges
  are not a subset of what the ledger says its sender holds. Bound the
  count of ranges a header may carry, or decode them sorted and merge once.
  Two-way door.
- **Since the last review:** a malformed message from a render node
  costing more than its sender stands since the review of commit
  `ba9d576c` (its finding 7). A message that does not decode now costs
  only its sender. A film whose ranges decode but are not its sender's
  still costs others.

### 3. A render node that is joining is never judged silent

- **Severity:** medium. **Verified.**
- **Issue:** #1149.
- **Evidence:**
  - `Members::Look` returns nothing on a timeout for any render node that
    is not live: `src/coordinator/run/members.cc:251`
    (`if (!member.IsLive() || …) return std::nullopt;`).
  - `src/coordinator/run/README.md:123-124`: "A joining render node's
    heartbeats are heard, and keep it joining."
  - Since ADR 0077, decision 5, a render node beats from `kRun` on, before
    it is ready.
  - While any render node is joining, the run checks neither that some
    device fits the frame nor whether it should be abandoned:
    `src/coordinator/run/frame_run.cc:115` and `:186`.
- **Why it matters:** a render node that hangs while it loads the stage, or
  is stopped, keeps its kernel's TCP answers coming, so keepalive does not
  end it. `HasJoining()` then stays true for the rest of the run. A frame
  that no device fits waits forever instead of failing, and the forked
  render node's failure no longer abandons the run.
- **Proposed change:** now that a joining render node beats, judge its
  silence as a live one's is judged. A stage's load may take minutes, but
  the heartbeat thread runs through it. Two-way door. The open question
  below asks whether "the rules of silence do not change" in ADR 0077 meant
  this.
- **Since the last review:** a frame that no device fits hanging stands
  since the review of commit `ba9d576c` (its finding 6), now only while a
  render node is joining.

### 4. The proof of the layers sees link edges, not includes

- **Severity:** medium. **Verified.**
- **Issue:** #1150.
- **Evidence:**
  - ADR 0075: "`python3 -m forge lint --only modules` is the proof, on the
    CMake targets." `forge/modules.py` reads the graph that CMake's
    `--graphviz` writes, which holds target links only.
  - `include/umbra/render/backend/sampler/sampler.h:154` includes
    `umbra/base/quantity/index.h`. `src/render/backend/sampler/CMakeLists.txt`
    declares `DEPENDS base::core` alone. The header builds only because
    each user brings `quantity` along.
  - `libumbra-gpu.so` compiles nine sources of five other modules
    (`src/device/gpu/backend/CMakeLists.txt:27-35`). It sees the headers of
    22 modules through `HEADERS` (`:36-41`) and links none of them, so none
    of those edges is in the graph.
- **Why it matters:** an include that crosses the layers the wrong way
  passes the lint as long as no link names it. The GPU module, which grows
  with every feature of the path tracer (OSL, volumes, curves on the
  roadmap), is the place the lint cannot see at all. The layers hold today
  by care, not by proof.
- **Proposed change:** add a check that every `#include "umbra/<group>/<module>/…"`
  of a module names itself or one of its declared dependencies, and treat
  a loadable module's `HEADERS` as edges of the graph. Two-way door.
- **Since the last review:** layering rules kept by review rather than by
  the lint stand since the review of commit `ba9d576c` (its finding 13),
  and before it since that of `8bf805a` (its finding 8). `APART` now holds
  the rules that review asked for. What it still cannot see is includes.

### 5. The render node's feed lock is held across film locks

- **Severity:** medium. **Verified.**
- **Issue:** #1151.
- **Evidence:**
  - `src/network/service/frame_feeds.cc:10-11`, the file's rule 1: "One
    lock guards all the feeds' state. A device's take holds it only to read
    and update that state."
  - `FrameFeeds::ReadyIfHandedOver` holds `mutex_` and calls
    `PartialFilms::HandedOver` (`src/network/service/frame_feeds.cc:276-281`;
    also `:228` and `:350`). `HandedOver` reads each device's `HostFilm`
    under that film's lock (`src/contract/pass/product_passes.cc:38`).
  - `HostFilm::Add` holds the film's lock through the device's copy into
    the host film and the fold (`include/umbra/contract/film/host_film.h:194-205`).
    On a GPU that copy is a device-to-host transfer of the whole film.
  - Every device takes `FrameFeeds::mutex_` before and after each batch
    (`NodeFeed::Take`, `src/network/service/frame_feeds.cc:511`, `:513`).
- **Why it matters:** while one GPU hands over a film of hundreds of
  megabytes, a second device that calls `ReadyIfHandedOver` holds the feed
  lock and waits on the GPU's film. Every other device of the render node
  then waits at its next batch boundary. Nothing deadlocks, since no cycle
  forms. But the devices stall on a hand-over, which the file's rule says
  they never do. The stall grows with the film's size, so with resolution
  and render vars, and with the number of devices.
- **Proposed change:** keep the passes handed over in an atomic of
  `PartialFilms`, updated by each `Add`, or read them after the feed lock is
  released. Two-way door.
- **Since the last review:** devices waiting on a lock that every device
  of the render node shares, between two batches, stands since the review
  of commit `ba9d576c` (its finding 14).

### 6. The documents describe a GPU device that the code has replaced

- **Severity:** medium. **Verified.**
- **Issue:** #1152.
- **Evidence:**
  - ADR 0011, lines 26-28: "The lights of the sky are decided and not built
    (#885). The path tracer of the GPU is decided and not built (#103). The
    GPU renders a placeholder that records the first hit." ADR 0071, line
    41, repeats the sky lights. #885 and #103 are closed. The escaped ray's
    light is in `include/umbra/render/backend/integrator/light_met.h:74`,
    and the GPU wavefront in `src/device/gpu/backend/paths.h:96`.
  - `docs/architecture.md:422-423`: the GPU "renders a batch of passes per
    launch, over the whole data window". The same document, at
    `:450-452`, says "Each stage is an OptiX launch over the paths still
    going", which the code does. The diagram at `:1437` says "one launch".
  - The same old account stands in `src/device/gpu/module.cc:31` and
    `include/umbra/device/gpu/module.h:105`.
- **Why it matters:** ADR 0072 asks comments and documents to say what is.
  A reader of the GPU's ABI, or of the ADR that governs the path tracer, is
  told of a device that no longer exists. Planned GPU work (OSL #105, the
  light hierarchy #1113) starts from these pages.
- **Proposed change:** amend ADRs 0011 and 0071 with a note that the GPU
  wavefront and the sky lights are built, and fix the three places of
  `docs/architecture.md` and the two GPU comments. Two-way door. See
  section 3.

### 7. A sampler runs through every render for texture reads that do not exist

- **Severity:** low. **Verified.**
- **Evidence:**
  - `include/umbra/device/pipeline/frame_render.h:72-75`: "A CPU device
    reads the tiles of its textures from their files while it renders. So
    the process's wait sampler samples every 100 ms while the pipeline
    lives." The span is opened at `:247-249` (`SamplingPace::kRender`).
  - No device reads a texture while it renders. `src/device/cpu/` holds no
    OpenImageIO call, and `include/umbra/render/backend/light/emitter.h:76`
    says "A rect and a dome do not read their texture either".
  - ADR 0074, line 277, and ADR 0076, line 109, state the same reads in
    the present tense.
- **Why it matters:** the comment and two ADRs state as fact what is not
  built, against ADR 0072. The 100 ms sampler costs about 1.5% of one core
  by ADR 0076's own measure, for waits it cannot find today.
- **Proposed change:** say in the comment and the ADRs that texture reads
  during the render are decided and not built. Keep or drop the render
  span. Either way is a two-way door.

### 8. Two mechanisms are written twice

- **Severity:** low. **Verified.**
- **Evidence:**
  - The frame rate as the nearest fraction of denominator at most 1000 is
    computed twice, by continued fractions. Each copy has its own
    `struct Fraction` and `kMaxDenominator`: `src/movie/encode.cc:68`,
    `:106`, and `src/coordinator/image/frame_rate.cc:53`, `:62`. Both
    functions are named `FrameRateOf`. The local `Fraction` shares its name
    with `quantity::Fraction`.
  - `network/protocol` owns how long one end has heard nothing
    (`SilenceWatch`, `include/umbra/network/protocol/liveness.h:89`), and
    has one user, the render node
    (`src/network/service/frame_service.h:317`). The coordinator node
    judges the same silence by hand: `src/coordinator/run/members.cc:251-252`.
- **Why it matters:** a fix to one copy misses the other. `movie` stands on
  `base` alone, so it cannot reach `coordinator/image`'s copy.
- **Proposed change:** move the nearest fraction to `base/quantity`, beside
  `Rational`, for both callers. Keep a `SilenceWatch` per member on the
  coordinator node. Two-way door.

### 9. Two lifetimes rest on the order of threads, not on a type

- **Severity:** low. **Verified.**
- **Evidence:**
  - The last device to commit a frame frees the host copies on its own
    thread. That walks Hydra's prim maps
    (`src/render/frontend/delegate/hydra.cc:488-501`). It is safe because
    the frame's thread waits in `AwaitNewestCommitted`
    (`src/render/frontend/session/session.cc:651`) and syncs nothing
    meanwhile. `src/render/frontend/session/frames_in_progress.h:288-290`
    states the precondition. Nothing enforces it.
  - `FrameSchedule` keeps a span of `ProductRender`s
    (`src/device/pipeline/frame_schedule.h:234`), whose pointers outlive
    the products that `RenderPass::Finish` destroys
    (`src/render/frontend/delegate/render_pass.cc:526`). Each later access
    is guarded only by `slot.left > 0`
    (`src/device/pipeline/frame_schedule.cc:167-171`).
- **Why it matters:** both hold today. A change that syncs a frame while
  devices still commit the one before, such as a deeper pipeline than ADR
  0036's one frame ahead, would race Hydra's map inserts against the free.
- **Proposed change:** none now. Assert the first precondition (no sync in
  progress while a device frees), as ADR 0059 asks for invariants no type
  expresses. Two-way door.

## 3. Documents to update

- **ADR 0011**, lines 26-28 and 77: the GPU path tracer and the sky lights
  are built; `include/umbra/core/single_source.h` is now
  `include/umbra/base/core/single_source.h`. A note at the top, as other
  ADRs carry, is enough.
- **ADR 0071**, line 41: the sky lights are built.
- **ADR 0003**, line 59: the CPU's hot path is "the render of a row of
  pixels". Since ADR 0071 it is an image tile. Mark 0003 as revised by 0071.
- **ADRs 0022, 0037 and 0038** speak of a protocol version, and each
  carries a note that ADR 0057 revises it. `CLAUDE.md`'s index gives
  them without "revised by 0057", as it does for 0024 and 0070. Add it.
- **ADR 0030**, line 120: "The schema's version is 3". ADR 0057's
  amendment keeps every schema at 1 in 0.X.Y. ADRs 0074 and 0076 also say
  the report's `schema` "stays 3". Mark them as revised by 0057.
- **ADRs 0074 (line 277) and 0076 (line 109):** texture reads while a
  device renders are decided and not built (finding 7).
- **`docs/architecture.md`:**
  - lines 422-423 and 1437: the GPU runs a wavefront of OptiX launches
    over 2²⁰ paths, not one launch per batch (finding 6);
  - line 153: ADR 0024 is revised by 0070, as `CLAUDE.md` says, beside
    0037 and 0038;
  - line 121: the render node's "join" and "leave" are `kReady` and `kBye`
    since ADR 0077;
  - lines 2204-2205: "Only the bridges and the render delegate are built
    with exceptions and RTTI". `ies`, `commit` and `session` are too
    (`cmake/UmbraModules.cmake:153`, each module's `EXCEPTIONS`), as ADR
    0075 and `CLAUDE.md` say;
  - line 660 and 674: true once finding 2 is fixed.
- **`src/coordinator/run/README.md:123-124`:** say whether a joining
  render node can be held silent (finding 3).
- **`apps/umbra/commands/render.h:106-107`:** the dry-run line carries no
  `schema`, and carries umbra's version and commit
  (`apps/umbra/commands/run_plan.cc:118-127`).
- **`include/umbra/render/backend/material/lambert.h:5-6` and
  `src/render/backend/material/README.md:9-10`:** the GPU shades with the
  Lambert BSDF too, not the CPU alone.
- **`CLAUDE.md`**, "Every module" line: ADR 0069 is listed twice.

No decision has changed in a way that needs a superseding ADR. Each item is
an amendment note.

## 4. What is working well

- **The layers.** Every module reaches only its group and the groups under
  it. `network` and `coordinator` include nothing of `render` or `device`.
  Hydra is included only in `delegate` and `session`. No bridge holds
  Hydra. Fixing finding 4 must not loosen these rules.
- **The pass ledger and the product film.** A pass is in one of four places
  at a time, and the ledger asserts it. A film folds into the second buffer
  and swaps at its last chunk. So a render node lost mid-film loses nothing
  folded, and a checkpoint copies only folded passes. With honest render
  nodes, no path counts a pass twice or loses one.
- **No protocol version.** The greeting carries the build, and the
  handshake compares version and commit. The one-way doors are few and
  named in *Formats that outlive a build*: the greeting's layout and the
  mDNS service type.
- **The hot path.** The CPU's stages are `[[clang::nonblocking]]` under
  `-Wfunction-effects`, and the escape hatches are few and documented.
  Each CPU device builds its spectral tables, sampler cache and path
  buffers on its own arena.
- **The render node's lock orders.** The concurrency audit found no pair of
  locks taken in both orders. `BlockFeed` releases its lock before it calls
  back into the feeds.
- **Exceptions and RTTI** stay in the bridges and the four modules
  `CLAUDE.md` names. No `try`, `catch`, `dynamic_cast` or `typeid` exists
  elsewhere.

## 5. Open questions

- **ADR 0077, decision 5,** says "The rules of silence do not change" for a
  joining render node that now beats. Was a joining render node meant to
  stay free of the silence rule, as the code has it (finding 3)?
- **The render settings chosen by name** live in the OpenUSD bridge
  (`SettingsPathNamed`, `src/base/bridge/usd/render_settings.cc:310-330`),
  added by 48f1c3c4. Both processes need it, which suits a bridge. But the
  choice of a render, and its error, is umbra's policy, which ADR 0017
  keeps out of a bridge. Is that intended?
  Bridges that hold umbra's decisions stand since the review of commit
  `ba9d576c` (its finding 16), and before it since that of `8bf805a`.
- **Adaptive sampling (ADR 0044)** makes the coordinator node wait until
  every pass before a decision point has folded. With a film interval of
  up to 60 s (ADR 0040), every render node may wait up to T at each
  decision point. How does the next product, or the next frame, fill that
  wait? The ADR does not say, and the code has not started.
- **The coordinator node's memory.** It reserves two buffers of each
  product's largest frame for the whole run. Deep pixels (ADR 0051) and
  cryptomatte (#574) multiply a film's floats. Is a run of many products
  with deep output expected to fit one coordinator node's memory?

## 6. The questions of the brief

- **Module boundaries:** findings 4 and 8, *What is working well* (the
  layers), the open question on the OpenUSD bridge.
- **Documents against code:** findings 6 and 7, section 3.
- **The render path and concurrency:** the frame goes from the commit
  (ADR 0013, `FramesInProgress`), with N+1 synced while N renders (ADR
  0036), to the devices' batches from one counter (ADRs 0021, 0071, 0078).
  It then goes through the partial films every T (ADRs 0040, 0058) to the
  fold into the product film and its write (ADRs 0043, 0052). With a
  checkpoint, the coordinator node copies the folded buffer between two
  folds, and writes on a thread of its own (ADR 0026). With remote render
  nodes, blocks and partial films cross one TCP connection (ADRs 0035,
  0037). The risks found: findings 1, 5 and 9. The devices read only their
  own memory while rendering, but for the pass counter, which they share by
  design.
- **The distributed design:** a remote device is not one device to the
  rest of umbra. The coordinator node sees render nodes, sizes each one's
  blocks by its rate (ADR 0040), and leaves its devices to the render node
  (ADR 0078). A render node that fails or leaves returns what it holds; one
  that joins mid-frame is announced the frame. Findings 1 to 3 are where
  this falls short. The protocol has no version tied to the major (ADRs
  0031, 0057). The decisions hard to reverse are the greeting's layout and
  the mDNS service type.
- **Growth:** finding 5 grows with devices and film size. Finding 4 grows
  with the GPU module. The open questions on adaptive sampling and on the
  coordinator node's memory.
- **Simplification:** finding 8. `SilenceWatch` has one user until the
  coordinator node uses it too.
