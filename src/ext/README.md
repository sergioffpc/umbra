# ext

The bridges to third-party libraries. A bridge makes one dependency
ergonomic for umbra, and is not the only way to it: who may call a
dependency, and when a bridge exists, are decided in
`docs/adr/0032-a-bridge-is-not-a-gateway.md`. A bridge holds nothing of
how umbra renders: the algorithms, policies and choice of device are the
modules' (`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`).

Each bridge is the module `umbra::ext::<dependency>`, with its sources in
`src/ext/<dependency>/` and its public headers in
`include/umbra/ext/<dependency>/`, defined with `umbra_add_ext_module`. A
bridge whose library holds process-wide state has an `Initialize`, called
once at startup, after the log is configured.

A bridge owns each of its dependency's handles with core's `HandleOwner`
(`umbra/core/handle_owner.h`), which releases it with the dependency's
function; an owner whose release can fail, such as a CUDA stream or an
OptiX context, also has a `Destroy` that returns the failure. The bridges
linked into the GPU module log through core's `LogHook`
(`umbra/core/log_hook.h`). Both are header-only, so that those bridges need
not link core.

## Scenes and geometry

The OpenUSD bridge, `umbra::ext::usd`, initializes OpenUSD and its plugins,
routes Tf's diagnostics into the log (`usd.h`), and opens stages for the
render delegate, `umbra::delegate` (`src/delegate/`), with OpenUSD's
errors and exceptions as `std::expected` (`stage.h`). It reads a stage's
render settings through the UsdRender schema, without Hydra, into umbra's
plain types: the RenderSettings prim a render uses, its products with the
framing they inherit, their vars, their samples per pixel from the
attribute its caller names, and the stage's time codes
(`render_settings.h`, its values in `settings_prim.h`), and the layers a
stage used, as its identity's digest reads them (`stage.h`), for a render
node and a coordinator alike. The coordinator, built without exceptions and
RTTI, reaches them through `scene.h`, a stage whose handle stays inside the
bridge. The render delegate reads the scene through OpenUSD's and Hydra's
own API.

The OpenSubdiv bridge, `umbra::ext::opensubdiv`, routes OpenSubdiv's
errors and warnings into the log and logs its version (`opensubdiv.h`).
The render delegate refines and evaluates subdivision surfaces with
OpenSubdiv's own API.

The OpenVDB bridge, `umbra::ext::openvdb`, initializes OpenVDB: it
registers its grid types and logs its version, and turns what OpenVDB
throws into a `core::Error` (`openvdb.h`). Nothing in umbra reads a
volume: the bridge stays, and the release image carries OpenVDB, so that
the library is built, linked and initialized by every release.

## Devices

The Embree bridge, `umbra::ext::embree`, creates the process's Embree
device and routes its errors into the log (`embree.h`), owns its scenes and
geometries (`owners.h`), turns a failed build into a `core::Error`
(`errors.h`), converts between Embree's types and umbra's
(`conversions.h`), and redeclares nonblocking the functions the CPU
device's hot path calls (`nonblocking.h`). The CPU device,
`umbra::device::cpu` (`src/device/cpu/`), builds its BVHs with them and
traces its rays through Embree's API.

The CUDA and OptiX bridges, `umbra::ext::cuda` and `umbra::ext::optix`, are
linked only into the GPU module (`src/device/gpu/backend/`), which links no
umbra module: they are built position-independent with
`umbra_add_ext_module(... LOADABLE ...)`, see core's headers, and
OptiX's math's too, without linking them, return their errors as messages, as the module does, and log
what they cannot return through the function and threshold the module
hands them (`SetLog`). Each of their calls takes the message of its error
as a format string and its arguments, core's `LazyFormat`
(`umbra/core/lazy_format.h`), and formats it only when it fails, so that a
call on the render's hot path allocates nothing when it succeeds. The CUDA
bridge owns GPU memory and streams (`owners.h`), translates the runtime's
errors (`errors.h`), wraps the runtime calls the module makes
(`runtime.h`) and converts a driver's device pointer into the runtime's
(`conversions.h`). The OptiX bridge loads the driver's OptiX runtime and
defines its function table (`optix.h`), translates its errors
(`errors.h`), owns its context, modules, program groups and pipelines
(`owners.h`), routes the context's messages and those of its compiles into
the log, and wraps the host calls the module makes (`host.h`). The GPU
module's programs trace rays and report hits through its inline functions
(`programs.h`), which take and give umbra's typed ray parameters, and call
OptiX's other device intrinsics directly.

The OSL bridge, `umbra::ext::osl`, creates the error handler that routes
the messages of OSL's shading systems into the log, logs OSL's version,
and measures the widest batch of shading points OSL can shade on the CPU:
16 or 8 lanes, or 0 where it shades one point at a time, as on arm64
(`osl.h`). `apps/umbra` lists that width with the CPU's devices.
Nothing in umbra compiles or runs a shader: the bridge stays, and the
release image carries OSL, so that the library is built, linked and
initialized by every release.

## Images and color

The OpenColorIO bridge, `umbra::ext::ocio`, routes OpenColorIO's messages
into the log and loads the process's config, the one `$OCIO` names or the
built-in ACES CG config, and validates it. It names a config's color
spaces, converts RGB triples from any of them into ACEScg, umbra's
reference color space, and converts ACEScg pixels into a display's signal
through one of its views (`ocio.h`). The render delegate converts the
colors it syncs with it, and `umbra::movie` (`src/movie/`) the frames it
encodes.

The OpenImageIO bridge, `umbra::ext::oiio`, sets OpenImageIO to loop on
oneTBB with OpenEXR's own thread pool off, and logs its version. It writes
and reads OpenEXR files: a render product as a single-part file of layers,
with the camera, the chromaticities and the frame's attributes, read back by
its header and the
RGB of a layer; and the multipart file of a run's checkpoint, part by part.
Every file is written to a temporary one renamed over it. It also digests
bytes and files with OpenImageIO's SHA-1 (`oiio.h`). `umbra::render`
writes the products with it and `umbra::resume` (`src/resume/`) the
checkpoint, and `umbra::movie` reads the frames it encodes.

The Open Image Denoise bridge, `umbra::ext::oidn`, logs OIDN's version
(`oidn.h`), owns its devices, buffers and filters, with the calls made
through them (`owners.h`), creates its devices with their output off and, on
the CPU, their threads left to oneTBB, turns the errors a device reports
into a `core::Error`, and converts umbra's image formats and qualities into
OIDN's. `umbra::render` (`src/render/`) denoises with them.

The FFmpeg bridge, `umbra::ext::ffmpeg`, routes FFmpeg's messages, and
libaom's through it, into the log and logs its version, license and
configuration (`ffmpeg.h`), and writes a movie (`movie.h`): it opens an
MP4 file with one AV1 stream, given a size, a sample aspect ratio, a frame
rate, the color description and the HDR10 static metadata, encodes the
10-bit Y′CbCr 4:2:0 pictures appended to it with libaom at constant
quality, and finishes it, into a temporary file renamed over the movie's.
`umbra::movie` computes the pictures and the metadata it writes.
FFmpeg is linked as its shared LGPL libraries, libavcodec, libavformat and
libavutil, and libaom through libavcodec
(`docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md`).

## Formats and network

The nlohmann/json bridge, `umbra::ext::json`, writes JSON (`json.h`): it
converts umbra's JSON value, a tree of plain types whose objects keep their
members in order, into nlohmann's, and serializes it to one line of compact
JSON, with bytes that are not UTF-8 replaced by U+FFFD, never thrown on. It
writes and never parses. nlohmann/json is header-only, so the bridge is
compiled into umbra and links no library. `apps/umbra` writes the stats
report with it.

The mjansson/mdns bridge, `umbra::ext::mdns`, speaks multicast DNS and
DNS-SD for one service instance of a service type its caller names
(`umbra::discovery` names umbra's). It encodes the query, the probe, the
announcement and the goodbye of an instance, given as a service type, an
instance name, a host, a port, IPv4 addresses and TXT key/value pairs, and
decodes any mDNS message into questions and PTR, SRV, A and TXT records, on
bytes (`records.h`). It opens one socket per interface with multicast, or on
one interface named, on port 5353 shared with `SO_REUSEPORT`, and sends,
receives and waits on them (`socket.h`). mjansson/mdns is a header of C, so
the bridge is compiled into umbra and links no library. `umbra::discovery`
(`src/discovery/`) finds a cluster over its sockets, which `apps/umbra`
opens.

## Cryptography

The libsodium bridge, `umbra::ext::sodium`, gives umbra the cryptography it
does not write itself (`sodium.h`): HMAC-SHA-256 over a message in parts,
the comparison of two tags in constant time, random bytes from the system's
secure generator, and the wiping of a secret. Its `Initialize` runs
libsodium's `sodium_init` once at startup. libsodium is C and throws
nothing; the bridge only views umbra's spans of bytes as its buffers.
`umbra::cluster` proves the cluster token with it
(`include/umbra/cluster/token.h`).

## Rules

- Bridges and the render delegate (`src/delegate/`) are the only targets
  built with `-frtti` and `-fexceptions`.
- Bridges and the render delegate are the only targets with default
  visibility in Release: the library's classes live in its shared objects,
  which hold subclasses outside umbra's LTO unit and the type_info that RTTI
  compares, so LTO must not devirtualize their calls nor umbra keep its own
  copy of their type_info.
- A bridge's public headers (`include/umbra/ext/<dependency>/`) expose
  only umbra types and include none of its library's headers, so that a
  caller never sees the library's types or exceptions, except the OpenUSD
  bridge's `stage.h`, which hands the render delegate the
  stage it opens, and its `render_settings.h`, which reads the stage it is
  given (its `scene.h` and `settings_prim.h` name no OpenUSD type), the
  Embree bridge's `owners.h`, `errors.h`, `conversions.h` and
  `nonblocking.h`, which the CPU device builds and traces its BVHs with, and
  the CUDA and OptiX bridges' headers, which take and hand the GPU module
  the types of CUDA and OptiX.
- Every exception the library may throw is caught inside the bridge and
  returned as `std::expected` with the core error type, except by the CUDA
  and OptiX bridges, whose libraries throw nothing and whose errors are
  messages, as those of the GPU module they are linked into.
