# bridge

umbra uses libraries that other people write: one reads scenes, one traces
rays, one encodes movies. Such a library is a dependency. Each has habits of
its own. One throws exceptions, one prints its errors, one hands out objects
that the caller must remember to release. umbra does none of these.

A bridge is the code that makes one dependency comfortable to use from umbra.
It does four things, where the dependency calls for them:

- it sets the library up, once, when umbra starts;
- it returns the library's errors and exceptions as umbra's errors;
- it sends the library's messages to umbra's log;
- it owns what the library hands out, and releases it.

For example, OpenImageIO may throw while it writes an image. A module calls
`WriteExr` of the OpenImageIO bridge instead, and gets a `std::expected` that
holds either success or an error.

A bridge is not the only way to reach the dependency. A module may also call
the dependency directly. `docs/adr/0032-a-bridge-is-not-a-gateway.md` decides
who may, and when a bridge exists. A bridge holds nothing of how umbra
renders. The algorithms, the policies and the choice of device belong to the
modules (`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`).

This page lists the bridges, by what umbra uses them for:

| Dependency | What it is | Bridge |
|---|---|---|
| OpenUSD | reads scenes | `usd` |
| OpenSubdiv | computes smooth surfaces from coarse meshes | `opensubdiv` |
| OpenVDB | stores volumes, such as smoke | `openvdb` |
| Embree | traces rays on a CPU | `embree` |
| CUDA | gives work and memory on an NVIDIA GPU | `cuda` |
| OptiX | traces rays on an NVIDIA GPU | `optix` |
| OSL | is a language for shaders, and runs them | `osl` |
| OpenColorIO | converts colors | `ocio` |
| OpenImageIO | reads and writes image files | `oiio` |
| Open Image Denoise | removes noise from images | `oidn` |
| Open PGL | learns from which directions light reaches each part of a scene | `openpgl` |
| FFmpeg | encodes movies | `ffmpeg` |
| nlohmann/json | reads and writes JSON | `json` |
| mjansson/mdns | finds other machines on the local network | `mdns` |
| libsodium | does cryptography | `sodium` |

Each bridge has one header that explains its dependency: the one named after
it, except `runtime.h` for CUDA, `records.h` for mjansson/mdns and `movie.h`
for what FFmpeg makes.

Each bridge is the module `umbra::base::bridge::<dependency>`. Its sources are
in `src/base/bridge/<dependency>/`, and its public headers in
`include/umbra/base/bridge/<dependency>/`. `umbra_add_bridge` defines it. Most
bridges have an `Initialize`, which sets up the library for the process and
logs its version. `apps/umbra` calls each one once at startup, after the log
is configured. The OptiX bridge's `Initialize` loads the driver's OptiX
runtime instead, and the GPU module calls it.

Where a dependency hands out handles, the bridge owns each one with core's
`HandleOwner` (`umbra/base/core/handle_owner.h`). The owner releases the
handle with the dependency's function. Some releases can fail, such as those
of a CUDA stream or an OptiX context. Their owners also have a `Destroy` that
returns the failure. The bridges linked into the GPU module log through
`diagnostic`'s `LogHook` (`umbra/base/diagnostic/log_hook.h`). Both are
header-only, so those bridges need not link `core` or `diagnostic`.

## Scenes and geometry

The OpenUSD bridge, `umbra::base::bridge::usd`, has four parts:

- `usd.h` initializes OpenUSD and its plugins. It routes Tf's diagnostics
  into the log.
- `stage.h` opens stages for the session of the render delegate,
  `umbra::render::frontend::session` (`src/render/frontend/session/`). It
  returns OpenUSD's errors and exceptions as `std::expected`. It also lists
  the layers a stage used, as the stage's identity reads them for its digest.
- `render_settings.h` reads a stage's render settings through the UsdRender
  schema, without Hydra, into umbra's plain types. It reads the
  RenderSettings prim a render uses, and its render products with the
  framing they inherit. It reads their render vars, and their samples per
  pixel from the attribute its caller names. It reads the stage's time codes
  too. `settings_prim.h` holds the values it reads.
- `scene.h` gives the same reads to the coordinator node, which is built
  without exceptions and RTTI. The stage's handle stays inside the bridge.

The coordinator node reads the values of the render settings this way. A
render node takes the settings' path and the time codes from here, and its
render delegate reads the values through Hydra. The render delegate reads the
scene through OpenUSD's and Hydra's own API.

The OpenSubdiv bridge, `umbra::base::bridge::opensubdiv`, routes OpenSubdiv's
errors and warnings into the log, and logs its version (`opensubdiv.h`). The
render delegate refines and evaluates limit surfaces with OpenSubdiv's own
API.

The OpenVDB bridge, `umbra::base::bridge::openvdb`, initializes OpenVDB. It
registers OpenVDB's grid types and logs its version. It turns what OpenVDB
throws into a `core::Error` (`openvdb.h`). Nothing in umbra reads a volume.
The bridge stays, and the release image carries OpenVDB. Every release then
builds, links and initializes the library.

## Devices

The Embree bridge, `umbra::base::bridge::embree`, has five parts:

- `embree.h` creates the process's Embree device and routes its errors into
  the log.
- `owners.h` owns Embree's scenes and geometries.
- `errors.h` turns a failed build into a `core::Error`.
- `conversions.h` converts between Embree's types and umbra's: matrices,
  boxes, the range of t a ray is traced over, the fraction of the shutter a
  ray is cast at, and a packet's lanes, with the ray and the hit in each.
- `nonblocking.h` declares again, as nonblocking, the functions that the CPU
  device's hot path calls.

The CPU device, `umbra::device::cpu` (`src/device/cpu/`), builds its BVHs, the
trees of boxes through which a ray finds what it hits, with these parts. It traces its rays through Embree's API. It converts the rays and
the hits of the light shapes itself (`src/device/cpu/bvh.cc`). The bridge
depends on `core`, `diagnostic`, `math` and `quantity` alone, and names no
rendering module.

The CUDA and OptiX bridges, `umbra::base::bridge::cuda` and
`umbra::base::bridge::optix`, are linked only into the GPU module
(`src/device/gpu/backend/`). The GPU module links no umbra module, and these
bridges follow it:

- They are built position-independent, with
  `umbra_add_bridge(... LOADABLE ...)`.
- They see the headers of `core`, `diagnostic` and `quantity` without
  linking them. The OptiX bridge sees the headers of `math` the same way.
- They return their errors as messages, as the GPU module does.
- They log what they cannot return through the function and threshold that
  the GPU module hands them (`SetLog`).

Each of their calls takes the message of its error as a format string and
its arguments, core's `LazyFormat` (`umbra/base/core/lazy_format.h`). The call
formats the message only when it fails. A call on the hot path then
allocates nothing when it succeeds.

The CUDA bridge has four parts:

- `owners.h` owns GPU memory and streams. A buffer's size and an offset
  into it are `Bytes` of `quantity`. The runtime takes them as a `size_t`
  of bytes, and the bridge converts at its call. Each GPU counts the bytes
  its buffers hold, by the account each buffer's allocation names. The
  caller says what each account holds.
- `errors.h` translates the runtime's errors.
- `runtime.h` wraps the runtime calls that the GPU module makes. The
  pitches of a 2D copy are `Bytes` too.
- `conversions.h` converts a driver's device pointer into the runtime's.

The OptiX bridge has five parts:

- `optix.h` loads the driver's OptiX runtime and defines its function table.
- `errors.h` translates OptiX's errors.
- `owners.h` owns OptiX's context, modules, program groups and pipelines.
- `host.h` wraps the host calls that the GPU module makes. It routes the
  messages of the context and of its compiles into the log. It gives the
  memory a build needs, and takes the memory a launch reads, as `Bytes`.
- `programs.h` holds inline functions through which the GPU module's
  programs trace rays and report hits. They take and give umbra's typed ray
  parameters, and take a ray's time as a fraction of the shutter. The
  programs call OptiX's other device intrinsics directly.

The OSL bridge, `umbra::base::bridge::osl`, creates the error handler that
routes the messages of OSL's shading systems into the log. It logs OSL's
version. It also measures the widest batch of shading points that OSL can
shade on the CPU (`osl.h`). The width is 16 or 8 lanes, or 0 where OSL shades
one point at a time, as on arm64. `apps/umbra` lists that width with the CPU's
devices. Nothing in umbra compiles or runs a shader. The bridge stays, and the
release image carries OSL. Every release then builds, links and initializes
the library.

## Images and color

The OpenColorIO bridge, `umbra::base::bridge::ocio`, routes OpenColorIO's
messages into the log. It loads and validates the process's config: the one
`$OCIO` names, or else the built-in ACES CG config. It names a config's color
spaces. It converts RGB triples from any of them into ACEScg, umbra's
reference color space. It converts ACEScg pixels into a display's signal
through one of the display's views (`ocio.h`). The render delegate converts
the colors it syncs with the bridge. `umbra::movie` (`src/movie/`) converts
the frames it encodes.

The OpenImageIO bridge, `umbra::base::bridge::oiio`, sets OpenImageIO to loop
on oneTBB, or on the calling thread where OpenImageIO has no oneTBB loop, with
the thread pools of OpenImageIO and OpenEXR off. It logs OpenImageIO's version.
It writes and reads OpenEXR files of two kinds:

- A render product, as a single-part file of layers. The file holds the
  camera, the chromaticities and the frame's attributes. The bridge reads
  back its header and the channels of a layer. It also adds one layer and
  some attributes to such a file, and keeps every other channel and attribute
  as it was; a check of the caller's runs before the new file replaces the
  old one.
- A run's checkpoint, as a multipart file, part by part. The bridge also reads
  the header of its first part alone.

A file's frame rate is a `quantity::Rational`, which the bridge converts to
OpenEXR's own rational.

The bridge writes every file to a temporary file, flushes it to the disk, and
renames it over the target. Then it flushes the directories of the file's
path, which hold its name. So a loss of power leaves the old file or the new
one whole (`whole_file.h`, inside the bridge). It also digests bytes and files
with OpenImageIO's SHA-1 (`oiio.h`). `umbra::coordinator::image` writes the
render products with the bridge. `umbra::coordinator::checkpoint`
(`src/coordinator/checkpoint/`) writes the checkpoint. `umbra::movie` reads
the frames it encodes. `umbra::denoise` (`src/denoise/`) adds the denoised
color to the frames on disk.

The Open Image Denoise bridge, `umbra::base::bridge::oidn`, logs OIDN's
version (`oidn.h`). It owns OIDN's devices, buffers and filters, and makes the
calls through them (`owners.h`). It creates each OIDN device with its output
off. On the CPU, it leaves the device's threads to oneTBB, and sets their
count when the caller gives one. It turns the errors
an OIDN device reports into a `core::Error`. It converts umbra's image formats
and qualities into OIDN's. `umbra::coordinator::image`
(`src/coordinator/image/`) denoises with the bridge.

The FFmpeg bridge, `umbra::base::bridge::ffmpeg`, routes FFmpeg's messages
into the log, and libaom's through FFmpeg. It logs FFmpeg's version, license
and configuration (`ffmpeg.h`). It writes a movie (`movie.h`) in three steps:

1. It opens an MP4 file with one AV1 stream. The caller gives the size, the
   sample aspect ratio, the frame rate, the color description and the HDR10
   static metadata. The color description says which pixel of its block a color
   sample lies on, and the bridge writes that into the stream and the MP4
   (`docs/adr/0084-color-samples-lie-on-the-top-left-pixel.md`). Both ratios are
   a `quantity::Rational`, which the bridge converts to FFmpeg's own.
2. It encodes each 10-bit Y′CbCr 4:2:0 picture appended to the movie, with
   libaom at constant quality. The encoder's `Quality` and `Speed` are two
   types, each asserted within libaom's range, so neither passes for the
   other.
3. It finishes the movie into a temporary file, and renames it over the
   movie's file.

`umbra::movie` computes the pictures and the metadata that the bridge
writes. The metadata's luminances are `quantity::Nits`, and the bridge hands
FFmpeg their cd/m². umbra links FFmpeg as its shared LGPL libraries:
libavcodec, libavformat and libavutil. It links libaom through libavcodec
(`docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md`).

## Path guiding

The Open PGL bridge, `umbra::base::bridge::openpgl`, logs Open PGL's version
(`openpgl.h`). It trains a guiding field: from the samples of bounces, it
learns from which directions light reaches each part of a scene (`field.h`).

- A sample is umbra's own type: a position and a direction of `math`, the
  light that came back, the density of the direction, and a distance of
  `quantity`.
- A field is created on the bounds of the scene. Each set of samples trains
  it, and a second set refines what the first taught.
- The bridge sets each field's limit on κ to `kKappaLimit`, Open PGL's
  default `PGL_VMM_MAX_KAPPA`. Open PGL keeps a lobe's width as a float mean
  cosine and stops it at the one of that limit, so its narrowest lobes hold a
  κ a little above it: `kLargestKappa`, 322,638.78, which the bridge derives
  by Open PGL's formulas.
- Open PGL trains in its deterministic mode, eight lanes wide, on the
  process's oneTBB threads. The same samples then give a field that answers
  the same, whatever their order and the number of threads.
- The field leaves the bridge as plain bytes, in the layout of Open PGL's
  `openpgl/surfacefieldexport.h`. No type of Open PGL leaves it.
- A distribution reads a trained field with Open PGL's own CPU code
  (`distribution.h`): the density of a direction at a point, and a direction
  drawn there, with or without the product with the cosine of a normal. umbra
  renders with its own reader
  (`include/umbra/render/backend/guiding/guiding_field.h`). Its tests and its
  benchmark compare it with the distribution.

Open PGL prints its errors to the standard output, where umbra writes its
results. So the bridge checks the samples, the bounds and the state of the
field before it calls Open PGL, and returns what it finds as a `core::Error`.

The field is bytes, and not types of the bridge, since the render backend, a
device's memory and the parts of `contract` that a device reads stand on no
bridge (`forge/modules.py`). Bytes cross the network, and are copied into a
device's memory, as they are. The render backend checks the layout from the
bytes themselves (`include/umbra/render/backend/guiding/field_arrays.h`). Its
caller hands it `kLargestKappa`, and it refuses a lobe of a larger κ.

## Formats and network

The nlohmann/json bridge, `umbra::base::bridge::json`, writes and reads JSON
(`json.h`). umbra's value is a tree of plain types whose objects keep their
members in order. The bridge converts it into nlohmann's, and serializes
the tree to one line of compact JSON. It replaces bytes that are not UTF-8
with U+FFFD, and never throws on them. It parses a JSON text back into the
same tree, and keeps integers apart from doubles. A size is written as its
whole number of bytes. A text that is not JSON fails with nlohmann's message.
nlohmann/json is header-only, so the bridge is compiled into umbra and links
no library. `apps/umbra` writes the stats
report with it, and `umbra stats` reads it back
(`docs/adr/0073-umbra-stats-shows-a-runs-report.md`).

The mjansson/mdns bridge, `umbra::base::bridge::mdns`, speaks multicast DNS
and DNS-SD for one service instance. With these two protocols, machines of a
local network find each other's services without a server. The caller names the service type, and
`umbra::network::discovery` names umbra's. The bridge has two parts:

- `records.h` works on bytes. It encodes the query, the probe, the
  announcement and the goodbye of an instance. An instance is given as a
  service type, an instance name, a host, a port, IPv4 addresses and TXT
  key/value pairs. It decodes any mDNS message into questions and PTR, SRV,
  A and TXT records. The host, the port and the addresses are `identity`'s
  types (`include/umbra/base/identity/network.h`). A record's TTL is a
  `std::chrono` duration of seconds.
- `socket.h` works on the network. It opens one socket per interface with
  multicast, or on one named interface. The sockets share port 5353 with
  `SO_REUSEPORT`. It sends, receives and waits on them. It converts the
  system's socket addresses to umbra's address and port.

mjansson/mdns is a C header, so the bridge is compiled into umbra and links no
library. `umbra::network::discovery` (`src/network/discovery/`) finds a
cluster over the bridge's sockets, which `apps/umbra` opens.

## Cryptography

The libsodium bridge, `umbra::base::bridge::sodium`, gives umbra the
cryptography it does not write itself (`sodium.h`):

- HMAC-SHA-256 over a message in parts, a tag that only a holder of the key
  can compute;
- the comparison of two tags in constant time;
- random bytes from the system's secure generator;
- the wiping of a secret.

Its `Initialize` runs libsodium's `sodium_init` once at startup. libsodium is
C and throws nothing. The bridge only views umbra's spans of bytes as
libsodium's buffers. `umbra::network::transport` proves the cluster token with
it (`include/umbra/network/transport/token.h`).

## Rules

- Bridges and four modules of `render/frontend`, `delegate`, `ies`, `commit`
  and `session`, are the only targets built with `-frtti` and `-fexceptions`.
- Bridges and those four modules are the only targets with default
  visibility in Release. A library's classes live in its shared objects.
  Those objects hold subclasses outside umbra's LTO unit, and the type_info
  that RTTI compares. LTO, link-time optimization, optimizes all of umbra as
  one unit. So LTO must not devirtualize their calls, which means that it must
  not replace a virtual call by a call of the one subclass it can see. And
  umbra must not keep its own copy of their type_info.
- A bridge's public headers (`include/umbra/base/bridge/<dependency>/`) expose
  only umbra types, and include none of the library's headers. A caller then
  never sees the library's types or exceptions. These headers are the
  exceptions:
  - the OpenUSD bridge's `stage.h`, which hands the render delegate the
    stage it opens;
  - the OpenUSD bridge's `render_settings.h`, which reads the stage it is
    given (its `scene.h` and `settings_prim.h` name no OpenUSD type);
  - the Embree bridge's `owners.h`, `errors.h`, `conversions.h` and
    `nonblocking.h`, with which the CPU device builds and traces its BVHs;
  - the CUDA and OptiX bridges' headers, which take and hand the GPU module
    the types of CUDA and OptiX.
- A bridge catches every exception its library may throw. It returns the
  exception as `std::expected` with the core error type. The CUDA and OptiX
  bridges are the exceptions. Their libraries throw nothing, and their
  errors are messages, as those of the GPU module they are linked into.
