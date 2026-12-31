# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
Before 1.0.0, breaking changes bump the minor version.

## [Unreleased]

## [0.7.0] - 2026-12-31

### ⚠ Breaking Changes

- Draw a run's frames in umbra stats, and rename --against
- Take the scene in umbra stats, as umbra encode does
- Render each run on CPU devices unless --devices asks for GPUs
- **penumbra:** Give each job one kind of device
- Refuse a product whose file leads out of the run directory
- Stop every frame at a pass, to review a sequence early
- **coordinator:** Guide a frame only when its stage asks for it (#1561)
- **pass:** Size every zone by one share by rate (#1563)
- **movie:** Run umbra encode on a farm, with one name per movie (#1577)
- **coordinator:** A run never denoises, and umbra keeps its names (#1595)

### Added

- Name the stats file of a run of one frame
- Carry each device's rays into the stats report and umbra stats
- Build ffprobe with FFmpeg's libraries in the deps image
- **device:** Count each device's held bytes by kind
- **network:** Send each render node's RSS and its uncounted bytes
- **metric:** Write the memory by kind to the stats report
- Show the memory by kind in umbra stats
- Show a render node's prims by type on one line in umbra stats
- Name the build type in the stats report
- Mark the figures that deserve attention in umbra stats
- Show checkpoints and slowed-down devices in umbra stats
- List the kind of each checkpoint in the dry run
- Print the devices as JSON with umbra devices --json
- **transport:** Keep control messages ahead of film data
- **bridge:** Train a guiding field with Open PGL
- **render:** Read a guiding field in code that CPU and GPU share
- **render:** Draw bounces from the material and a guiding field
- **render:** Refuse lobes too narrow, or at a negative distance
- **render:** Refuse every lobe narrower than Open PGL writes
- **coordinator:** Read umbra:pathGuiding and each camera prim
- **network:** Add the messages of a learning phase
- **cpu:** Keep the light samples of a learning render
- **session:** Trace a frame's learning rounds on a render node
- **network:** Send a guiding field in chunks
- **coordinator:** Learn each guided frame's field, then guide the nodes
- **coordinator:** Show and report each frame's learning phase
- **coordinator:** Say why a frame is unguided, and the field's figures
- **cpu:** Leave the colors of a learning trace in a film
- **network:** Add the small image messages of a learning phase
- **session:** Send each camera's small image after a round
- **coordinator:** Show the small image of a guided frame first
- **coordinator:** Give the size of each small image a frame learns on
- **contract:** Learn the guiding field in 4 rounds
- **render:** Draw a guided bounce from the field times the cosine
- **render:** Share the math of a learning phase's light samples
- **gpu:** Guide and learn on GPU devices
- **coordinator:** Guide runs on GPUs
- **device:** Count the guiding field under a kind of memory of its own
- **guiding:** Leave unauthored stages unguided on GPU devices
- Render each image tile through all its passes (#1452)
- **render:** Show the direction that path guiding learned as a var (#1493)
- **movie:** Write the movies' figures, and show them in umbra stats (#1576)
- **denoise:** Add umbra denoise, which denoises the frames on disk (#1578)
- **lint:** Hold the includes of apps/umbra to the module check (#1582)
- **movie:** Choose umbraDenoise or the color for a whole product (#1592)
- **product:** Render a rectangle of the image with --crop (#1593)
- **denoise:** Write stats.denoise.json, and show it in umbra stats (#1597)
- **penumbra:** Add host add, and let the agent follow the engine (#1603)
- **denoise:** Take --devices, and keep one kind of device per product (#1600)
- **penumbra:** Add setup, which sets up the farm's engine (#1612)
- **penumbra:** Add host sync, which brings every host up to date (#1613)
- Name the frames to look at in umbra stats (#1615)
- Run umbra denoise on a farm, with --dry-run and exit status 75 (#1596)
- **penumbra:** Show each host's devices and software in penumbra host (#1614)
- **device:** Estimate a frame's memory by prim and by kind (#1619)
- **penumbra:** Add penumbra farm, which shows the farm as a whole (#1622)
- **penumbra:** Denoise a job's frames in a job that follows it (#1625)
- **device:** Lay out a memory estimate as a tree of the stage's prims (#1624)
- **device:** Say what filled a device's memory when it runs out (#1618)
- Say whether a frame fits each device, with umbra check (#1658)
- **penumbra:** Queue a denoise task that exits 75 again (#1663)
- **penumbra:** Encode a job's movies in a job that follows it (#1664)
- Name frames almost black or that jump in brightness (#1708)

### Fixed

- Show one hint for each rule in umbra stats
- Name the render command when umbra encode finds no run
- **ci:** Join the deps manifest list when the toolchain is published
- Write every rate as per, not a
- Read the expected clang version from the manifest
- **devcontainer:** Give dev its runtime dir, drop the early key check
- **machine:** Leave the page cache out of a CPU device's ram share
- **metric:** Keep the RSS test's writes in release builds
- **session:** Free the RSS test's memory to the system
- **product:** Keep the sign of a time code between -1 and 0
- **validation:** Check the textures that held materials and lights read
- **penumbra:** Report no exit status for a container that never ran
- **transport:** Choose another port when the loopback has it taken
- End umbra when its crash report hangs
- **subdivision:** Dice a mesh for its largest-looking instance
- **coordinator:** Warn of every leave for a problem
- **directory:** Refuse frames that share a file name
- **penumbra:** Keep the heartbeats going while an image is pulled
- **discovery:** Wait longer after each run that fails
- **penumbra:** End an invocation that its host does not have
- **checkpoint:** Refuse to resume under another color configuration
- **checkpoint:** Refuse to resume from another color config path
- **movie:** Put the color samples where the file says they lie
- **thread:** Give every pool thread its signal stack
- **diagnostic:** Leave a checkpoint's passes out of the rate
- Sum the rays per second of devices of one name
- Show how often films came in umbra stats
- **directory:** Refuse to encode a run that lacks frames
- **penumbra:** Neither repeat nor lose output when an agent restarts
- **bridge:** Flush each image to the disk before its frame is done
- **service:** Stop, and notice a silence, before the acceptance
- **coordinator:** Hold the 5 s between two Ctrl-C while the stage opens
- Take the CPU throttled share from the quota's periods
- **movie:** Refuse a layer without R, G and B before the first pass
- **coordinator:** Warn of a render node slow to open its stage
- **penumbra:** Run the engine on PostgreSQL and MariaDB too
- **penumbra:** Let go of an invocation whose container was removed
- End a hung crash report when SIGALRM starts blocked
- **quantity:** Write time codes without an exponent
- Set the crash report's alarm after its handler
- **ci:** Cancel a CodeQL analysis only for a newer one of its language
- Mark only the figures that a hint or a wait is really about
- Say when a device's slowdown is unknown in a comparison
- **penumbra:** Ask umbra for the GPUs on the host's network
- Create the directory of a movie that its product names
- **service:** Drop the played link's bytes once its far end closes
- **network:** Time a frame's first film from its first block
- **coordinator:** Begin a guided frame's product lines after learning
- **coordinator:** Guide the surfaces that bound a field's samples
- **render:** Let roulette judge a guided bounce as its material's own
- **render:** Read a guiding region whose weights do not add up to 1
- **coordinator:** Fail a learning phase that Open PGL refuses
- **gpu:** Compile GPU programs before the render, keep OptiX's cache (#1471)
- **gpu:** Start rays off a triangle where the OptiX Toolkit bounds it (#1472)
- **run:** Count a render node's passes once, whatever its films hold (#1488)
- Suppress TSan on OpenImageIO's thread pool in read_image (#1490)
- **deps:** Instrument Open PGL with ThreadSanitizer for the tsan preset (#1492)
- **coordinator:** Set up the thread that trains a guiding field (#1518)
- **coordinator:** Checkpoint a frame that ends on an error (#1520)
- **coordinator:** Let a free render node take a frame's tail (#1521)
- **coordinator:** Bound a suspend's wait for a render node that hangs (#1523)
- **coordinator:** Refuse counts that wrap, and bound what it keeps (#1565)
- **pipeline:** Make the pipeline the one owner of a device's standing (#1591)
- **penumbra:** Bring a host's agent back after a reboot (#1594)
- **release:** Describe the release archives in the image's SBOM (#1610)
- **protocol:** Build the fuzzers with the source of FilmImageTiles (#1611)
- Keep OpenImageIO off a thread pool of its own (#1617)
- The stop handler writes nothing, the stop watcher says so (#1653)
- **pipeline:** Walk a memory tree backward without wrapping the index
- Suppress TSan on OpenImageIO's table of ustrings
- **penumbra:** Digest a secret's value with scrypt, not SHA-256

### Performance

- **device:** Trace a CPU device's camera rays in coherent packets
- **render:** Turn a guiding region's lobes once, and sum 8 at a time
- **device:** Trace a learning phase into an array made once
- **gpu:** Make a guided GPU pass cheaper, and guide GPU runs by default (#1481)
- **protocol:** Send a partial film as the image tiles of its zones (#1559)

## [0.6.1] - 2026-12-21

### Fixed

- **ci:** Run lint-cpp over every file when the module check changes (#1163)
- **coordinator:** Send to a joining render node through its outbox (#1162)
- **diagnostic:** End a cancelled or suspended frame's line with why (#1165)

## [0.6.0] - 2026-12-20

### ⚠ Breaking Changes

- Write a run's directory under output/ by default
- Split the aside wait from the film wait
- Keep every schema at 1, and check the dry-run line's build
- Choose the render settings by their prim's name

### Added

- Show the sampled waits on the progress's IO line
- Type sizes as Bytes and shares as Fraction
- **protocol:** Carry the sampled waits as nanoseconds
- **quantity:** Name the identities, indices and counts of a run
- Relay a pipe's lines above the progress line
- **transport:** Name the render node's host in its hello
- **service:** Beat from the run on, while the stage opens
- **protocol:** Carry the render node's sampled waits in its heartbeat
- Count the render nodes of the machine on the IO line
- **core:** Mark constant tables that single-source code indexes
- **gpu:** Run the path tracer as a wavefront on the GPU
- **device:** Render on the GPUs by default
- **ci:** Choose a change's checks by the components it touches
- **lint:** Lint each kind of file in a job of its own
- **ci:** Classify the files of a dispatched run
- **deps:** Build only the missing layers, and dispatch only for news
- **ci:** Follow a push's files, in ci and codeql
- **ci:** Start a night only for more than documents
- **ci:** Name each job after what it runs
- **gpu:** Sleep a GPU's host thread while it waits for a batch
- **metric:** Say when a device renders too little to pay for itself
- **device:** Measure the CPU and the GPU rendering together
- **device:** A GPU that fails as it renders sits out
- **device:** Count the rays devices trace, and report rays per second
- Leave a product's tail to the faster devices
- Size a device's first batch when it starts ahead of the others
- Share passes by rate and count the tail in whole passes
- Start every frame's render phase at its first commit
- Carry a render node's host films from frame to frame

### Fixed

- Build the fuzz targets against typed sizes and shares
- **camera:** Give 0 as the frame time of a span that is no number
- **transport:** Drop an include the typed render node id leaves unused
- Write the forked render node's lines through its coordinator node
- Relay a forked render node's SIGQUIT report while its reader lives
- **ci:** Find the bench base past idle nights; name lint's profiles
- **service:** Send kReady after every heartbeat built before it
- **protocol:** Refuse a film interval that rounds past the largest count
- **ci:** Keep a fuzz job's crash from exhausting the API rate limit
- **protocol:** Refuse a duration in seconds that would not cross back
- **ci:** Check the versions manifest and the prose of every change
- **ci:** Fuzz a change to the fuzz runner, and name its jobs
- **ci:** Run ci-night on every event, so that no job skips with it
- **protocol:** Send figures read from the wire as the same bytes
- **protocol:** Hold a block's film interval in whole nanoseconds
- Wait for every device a product expects before a large batch
- Record the same header paths in every build tree
- **penumbra:** Drive podman's REST API and chisel the penumbra image
- Refuse unknown render settings as a usage error
- Lose a joining render node that is silent for 5 s
- Count a render node's handed-over passes without the films' locks
- Refuse a partial film of passes its sender does not hold
- Give each render node its own send path on the coordinator node

### Performance

- **pixel:** Start the filter's inversion from a table of its inverse

## [0.5.0] - 2026-12-17

### ⚠ Breaking Changes

- Call the top-level acceleration structure the TLAS
- Leave the GPU devices out of renders

### Added

- **coordinator:** Give each figure of the frame summary its own line
- **coordinator:** Give each figure of the cluster map its own line
- **render:** Give the container hints' remedies for Podman alone
- **discovery:** Say the coordinator's build in its TXT record
- Give the Cornell box's white surfaces colors of their own
- **core:** Type quantities, indices, counts and fractions
- **math:** Type angles and lengths by their unit
- **sampling:** Type densities by their measure
- Fuzz the IES, TILT and checkpoint parsers
- **device:** Size each device's batches to about 100 ms
- **device:** Leave the last passes to every device
- **core:** State the contracts of the rendering code
- **spectrum:** Uplift colors and reduce spectra to XYZ
- **integrator:** Carry paths as four wavelengths
- **render:** Tag products with their chromaticities
- **math:** Bound how far a point rounds off its surface
- **sampling:** Choose among weights
- **spectrum:** Tint a light by its color temperature
- **light:** Sample the lights that have a shape
- **material:** Add the fallback material's BSDF
- **integrator:** Estimate the direct light of a first hit
- **integrator:** Sample the direct light of a surface
- **device:** Render direct light on the CPU
- **delegate:** Warn of the lights that no device samples
- **material:** Sample the fallback material's BSDF
- **sampling:** Carry the ratios of a path's densities to the hero's
- **light:** Give the density of a point a ray met on a light
- **integrator:** Weigh the light a path finds by MIS at each vertex
- **integrator:** End paths by Russian roulette
- **integrator:** Follow a path from vertex to vertex
- **device:** Bounce the paths of a CPU device
- **light:** Sample point, distant and dome lights
- **film:** Apply the camera's physical exposure
- **integrator:** Drop the samples that are not finite
- **coordinator:** Report the samples each device drops

### Fixed

- **core:** Document the operators and widen the nvcc check
- **device:** Hold a distant light's angle apart from a light's size
- **cluster:** Size the socket buffers through std::chrono
- **cluster:** Tell a coordinator that is gone from a silent one
- Give samples per pixel and pass counts one width each
- **sampling:** Draw each frame's samples by its number in the run
- **math:** Close the gaps of the angle and length lint
- **resume:** Refuse a product beyond a checkpoint's parts
- **delegate:** Refuse an IES profile by its counts before reading it
- **light:** Keep the normal of a small shape far away
- **lint:** Quote the readability table's headers for Python before 3.12
- **lint:** Name the readability table's headers instead of quoting them

### Performance

- **device:** Render a CPU device's batches in tiles
- **integrator:** Play Russian roulette from the second bounce

## [0.4.0] - 2026-12-14

### Added

- **math:** Type points, vectors and transforms by their space (#774)
- **lint:** Make CLAUDE.md hold the daily work, checked by a validator (#776)
- **math:** Type unit-length directions (#785)
- **lint:** Write the checks' failures as JSON and the tests as JUnit (#779)
- **lint:** Make a never-reseated local pointer const (#789)

### Fixed

- Instrument Embree with ThreadSanitizer for the tsan preset
- **deps:** Extract the NVIDIA and ispc archives as root's files (#721)
- **devcontainer:** Run umbra in the integrated terminal when debugging (#756)
- **devcontainer:** Pass umbra's arguments in the launch's args (#770)
- Take --devices=all for every device (#772)
- Keep every test's environment and labels (#787)
- **math:** Keep a normal of unit length on a miss (#802)
- **core:** Keep UMBRA_DEBUG_ASSERT out of nvcc's constant evaluation (#817)
- Keep OpenImageIO on one thread in the reference image tests (#819)
- Chart the chi-square test on umbra::math's types (#823)
- **film:** Compute the filter's cumulative near 0 without cancellation (#821)

### Performance

- **device:** Copy a CPU device's prims into a monotonic arena (#784)

## [0.3.0] - 2026-12-09

### ⚠ Breaking Changes

- Move the decisions that are umbra's out of three bridges (#678)

### Added

- **render:** Check a render without rendering it, with --dry-run
- **penumbra:** The engine, which holds the queue and the hosts
- **penumbra:** Publish the engine's HTTP API for scripts and tools
- **penumbra:** The agent, which runs each task in a container
- **penumbra:** The command line, render, status, log, stop and host
- Run the arm64 image on the Apple M1 (#686)
- **core:** Assert the invariants no type expresses (#682)
- Build linux/arm64 for Armv8.2-A with FP16, DotProd and RCPC (#707)
- **coordinator:** Close the stage before the run begins (#713)
- Build the GPU module on arm64 as on amd64 (#709)

### Fixed

- **ci:** Keep quotes out of forge's f-string replacement fields
- **delegate:** Catch exceptions at every public function of the delegate (#671)
- **coordinator:** Lose a render node whose message is malformed (#674)
- **coordinator:** Beat from a thread of its own (#675)
- **coordinator:** Fail a frame that fits no device of any render node (#676)
- **device:** Wait for the GPU's stream when a commit fails (#691)
- **delegate:** Retire a device that runs out of memory for the run (#684)
- **remote:** Send what a render node posts on the outbox's own thread (#699)
- **core:** Say the broken invariant under RTSan, not RTSan's report (#704)
- Include the headers of the split files once by #pragma once (#708)
- **ext:** List value-clip layers in the stage's identity (#712)

## [0.2.1] - 2026-12-07

### Fixed

- **coordinator:** Fail the run at once when a frame cannot be written (#648)
- **coordinator:** Fail a local run whose render node never joins (#647)
- **remote:** Keep a film's buffers until its send has ended (#649)
- **cluster:** Let umbra render's render node wait for its welcome (#647)

## [0.2.0] - 2026-12-06

### ⚠ Breaking Changes

- **delegate:** Name the denoised color's source 'denoised' (#332)
- Coordinator, render settings without Hydra, deterministic USD (#540)
- Render through the coordinator and its render nodes (#546)
- Name the run directory after its frames, for farm tasks of a root (#571)
- **cluster:** Prove a shared cluster token on every connection (#605)
- Umbra encode refuses a movie that exists; drop --overwrite (#606)
- Name the tev viewer as a URL, --display=tev://host[:port] (#608)
- **coordinator:** Choose each render node's film interval (#610)
- **render:** Let the run directory decide what a run does (#609)
- Rename umbra render-node to umbra join (#607)
- **coordinator:** Confirm a cancel with a second Ctrl-C (#621)

### Added

- **core:** Show the progress of each phase on stderr (#76)
- Open the stage of the scene umbra render is given (#79)
- Sync the camera and render settings through hydra into the scene (#80)
- Sync polygonal meshes through hydra into the scene (#81)
- Sync instancing through hydra into the scene (#82)
- Sample motion within the shutter into the scene (#85)
- Sync materials into the scene as neutral material networks (#86)
- Sync usdlux lights through hydra into the scene
- Sync prims into host copies and commit them to the devices (#120)
- Render a range of frames, committing only what changed (#121)
- **ext:** Read lpe and primvar render vars (#131)
- Read portal lights, tied to their domes (#138)
- **gpu:** Commit into GPUs and build OptiX acceleration structures (#140)
- **ext:** Read the camera's physical exposure (#132)
- Read IES profiles into the lights (#136)
- Read MeshLightAPI emission into the meshes (#137)
- Commit into CPU devices and build Embree BVHs (#139)
- **ext:** Keep meshes whose primvars have an elementSize (#144)
- **ext:** Read skinned points from UsdSkel's ext computations (#148)
- **ext:** Keep the sample at the frame among the motion samples (#146)
- **ext:** Apply IES profiles' TILT data (#147)
- Render the first image on the CPU with a placeholder integrator (#149)
- Annotate the hot path nonblocking and bind arenas' memory (#152)
- Show the render live in tev beside the OpenEXR files (#153)
- Denoise render products through Open Image Denoise (#154)
- Render on the GPU through OptiX with the placeholder integrator (#155)
- **ext:** Render subdivision surfaces through OpenSubdiv (#164)
- **lint:** Cache clang-tidy results across runs (#167) (#168)
- Render frames in sample passes from one counter (#232) (#240)
- Measure and report every phase of a frame's pipeline (#268)
- **remote:** Render a frame on workers of a cluster (#294)
- Write framesPerSecond into render products (#299)
- **delegate:** Report the time load and write spend blocked on io (#300)
- **remote:** Let workers join a run in progress and leave cleanly (#301)
- Write each render into its own run directory (#311)
- Let the coordinator listen on a port that --port names (#317)
- Publish each release as a github release with signed assets (#313)
- **delegate:** Name the default time's frame 'Frame default' (#318)
- Fuzz the parsers of bytes from the network with ClusterFuzzLite (#319)
- Encode the frames of a run into HDR10 AV1 movies (#322)
- Suspend and cancel a run, with periodic checkpoints (#323)
- **device:** Render the base color of what each camera ray meets (#331)
- **remote:** Report each worker's network and work time (#339)
- **remote:** Hold a silent or disconnected peer failed, and recover (#345)
- Resume a run from its checkpoint (#344)
- **delegate:** Hint at the end of a run what the system held back (#346)
- **delegate:** Render the products of a frame overlapped on the devices (#353)
- Build, test and release umbra natively on amd64 and arm64 (#387)
- Informative benchmarks (#388)
- Add umbra completion bash, generated from the command tables (#409)
- **delegate:** Run devices one frame ahead (#386)
- **cluster:** Refuse a peer of another build of umbra at the handshake (#461)
- **delegate:** Copy a device's film for a display only when it asks (#472)
- Report the signal and the stack when umbra crashes (#476)
- Print the stacks of a running umbra on SIGUSR1 and SIGQUIT (#489)
- **remote:** Hold the workers' passes in a periodic checkpoint (#485)
- Name umbra's own functions in the stack reports (#497)
- **coordinator:** Render a run across a changing cluster (#545)

### Fixed

- **lint:** Accept merge commits on release and hotfix branches (#75)
- Keep default visibility for third-party classes in the bridges (#84)
- Read light textures with no color space as sRGB or scene-linear
- **ext:** Write half EXR channels as half (#157)
- **lint:** Check the worktree being committed (#166)
- **device:** Read a gpu's numa node without a sign change (#198) (#201)
- **ci:** Tag the signed manifest, not a new image index (#213)
- **devcontainer:** Draw tev with Mesa's software renderer (#215) (#216)
- **deps:** Add xauth so tev can use the forwarded X11 display (#214) (#218)
- **core:** List oidn among the log filter's components (#234)
- **core:** Cut the progress line at a UTF-8 code point boundary (#235)
- **ext:** Open the built-in config ADR 0007 names (#236)
- **delegate:** Normalize instance rotations before making matrices (#237)
- Accept an IPv6 tev host only in brackets in --display (#238)
- **delegate:** Refuse primvar vars of more than 4 components (#239)
- **delegate:** Count a quaternion dataType as 4 components (#243)
- Render the cornell box's meshes as authored polygons (#252)
- **device:** Write every plane of a gpu device's film (#254)
- **device:** Build every embree scene of a cpu device robust (#264)
- **cluster:** Keep the protocol at version 1 until umbra 1.0.0 (#328)
- **cluster:** Give the program's cluster test a target of its own (#371)
- Write the checkpoint of products of different resolutions (#354)
- **delegate:** Sync the edits made to the stage between frames (#394)
- Match a resumed scene by its canonical path (#401)
- Round the tev packet's half values a block at a time (#403)
- **device:** Grow a film's pass ranges instead of reserving one per pass (#402)
- **ci:** Check an optional TARGET's choices only when it is given (#414)
- **ci:** Pass SUPPRESS through the type of an optional TARGET (#417)
- Read no pass counter of a product once it is finished (#420)
- **delegate:** Leave every product of a frame the device finds halted (#422)
- **device:** Have a cpu batch read only memory on its node (#456)
- **remote:** Send each worker's data from a queue outside the stage lock (#459)
- **remote:** Encode the structs that cross the wire member by member (#457)
- **remote:** Wake the waits on Workers at every commit (#464)
- **core:** Name arm64 CPUs and leave unknown cache sizes out (#465)
- **remote:** Keep a change set once on a cluster coordinator (#469)
- **remote:** Have a halted render end the workers' waits for a worker (#471)
- **remote:** Hold a worker's passes until its film is taken in (#462)
- **remote:** Ring the return bell on every return of passes (#481)
- **remote:** Keep a worker lost when its leave is read after the loss (#482)
- Report the crashing frame when its code has no unwind info (#480)
- **deps:** Build OIDN's ISPC kernels for the M2, and audit arm64 for SVE (#475)
- **remote:** Hold failed a worker whose send makes no progress (#483)
- Lint on arm64 too, and clear its clang-tidy errors (#490)
- Name the Cornell box's render settings final (#488)
- **coordinator:** Double the no-rate film allowance per render node lost (#560)
- **coordinator:** Lose no render node for the films it does not send (#566)
- **core:** Write a render node's lines below the progress line
- **remote:** Name the render node that joined a run

### Performance

- Format CUDA and OptiX errors only when they fail (#184) (#205)
- **delegate:** Keep render buffers across frames (#189) (#202)
- **delegate:** Refine the faces of one subdivision mesh in parallel (#269)
- **delegate:** Wait on a bell where devices and checkpoints polled (#478)

## [0.1.0] - 2026-11-25

### Added

- Adopt the developer certificate of origin (#5)
- **core:** Log diagnostics to stderr and initialize the libraries (#37)
- List render devices, render on them, add version and help (#39)
- Stop with a fatal error on a CPU without x86-64-v3 (#46)

### Fixed

- **devcontainer:** Drop the GPU host requirement that breaks Podman
- **devcontainer:** Fix the host setup for GHCR login, CDI and SSH (#11)
- **deps:** Keep the compiler cache image whole (#23)
- Launch umbra from the build tree's bin in VS Code (#27)
