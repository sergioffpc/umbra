# ext

Bridges to third-party libraries that need RTTI or exceptions. Each bridge is
the module `umbra::ext::<dependency>`, with its sources in
`src/ext/<dependency>/` and its public headers in
`include/umbra/ext/<dependency>/`, defined with `umbra_add_ext_module`.

The OpenUSD bridge, `umbra::ext::usd`, initializes OpenUSD and its plugins,
routes Tf's diagnostics into the log, and opens stages for the render
delegate, `umbra::delegate` (`src/delegate/`).

A bridge owns each of its dependency's handles with core's `HandleOwner`
(`umbra/core/handle_owner.h`), which releases it with the dependency's
function; an owner whose release can fail, such as a CUDA stream or an
OptiX context, also has a `Destroy` that returns the failure. The bridges
linked into the GPU module log through core's `LogHook`
(`umbra/core/log_hook.h`). Both are header-only, so that those bridges need
not link core.

The Embree bridge, `umbra::ext::embree`, creates the process's Embree
device and routes its errors into the log (`embree.h`), owns its scenes and
geometries (`owners.h`), turns a failed build into a `core::Error`
(`errors.h`), converts between Embree's types and umbra's
(`conversions.h`), and redeclares nonblocking the functions the CPU
device's hot path calls (`nonblocking.h`). The CPU device,
`umbra::device::cpu` (`src/device/cpu/`), builds its BVHs with them.

The CUDA and OptiX bridges, `umbra::ext::cuda` and `umbra::ext::optix`, are
linked only into the GPU module (`src/device/gpu/backend/`), which links no
umbra module: they are built position-independent with
`umbra_add_ext_module(... LOADABLE ...)`, see core's headers without
linking it, return their errors as messages, as the module does, and log
what they cannot return through the function and threshold the module
hands them (`SetLog`). Each of their calls takes the message of its error
as a format string and its arguments, core's `LazyFormat`
(`umbra/core/lazy_format.h`), and formats it only when it fails, so that a
call on the render's hot path allocates nothing when it succeeds. The CUDA
bridge owns GPU memory and streams
(`owners.h`), translates the runtime's errors (`errors.h`), wraps the
runtime calls the module makes (`runtime.h`) and converts a driver's device
pointer into the runtime's (`conversions.h`). The OptiX bridge loads the driver's OptiX
runtime and defines its function table (`optix.h`), translates its errors
(`errors.h`), owns its context, modules, program groups and pipelines
(`owners.h`), routes the context's messages and those of its compiles into
the log, and wraps the host calls the module makes (`host.h`).

The Open Image Denoise bridge, `umbra::ext::oidn`, logs OIDN's version
(`oidn.h`), owns its devices, buffers and filters, with the calls made
through them (`owners.h`), creates its devices with their output off and,
on the CPU, their threads left to oneTBB, turns the errors a device
reports into a `core::Error`, and converts umbra's image formats and
qualities into OIDN's. The render delegate denoises with them.

The nlohmann/json bridge, `umbra::ext::json`, writes JSON (`json.h`): it
converts umbra's JSON value, a tree of plain types whose objects keep their
members in order, into nlohmann's, and serializes it to one line of compact
JSON, with bytes that are not UTF-8 replaced by U+FFFD, never thrown on. It
writes and never parses. nlohmann/json is header-only, so the bridge is
compiled into umbra and links no library.

The mjansson/mdns bridge, `umbra::ext::mdns`, speaks multicast DNS and
DNS-SD for one service instance of `_umbra._tcp.local.`. It encodes the
query, the probe, the announcement and the goodbye of an instance, given as
an instance name, a host, a port, IPv4 addresses and TXT key/value pairs,
and decodes any mDNS message into questions and PTR, SRV, A and TXT
records, on bytes (`records.h`). It opens one socket per interface with
multicast, or on one interface named, on port 5353 shared with
`SO_REUSEPORT`, and sends, receives and waits on them (`socket.h`).
mjansson/mdns is a header of C, so the bridge is compiled into umbra and
links no library.

The FFmpeg bridge, `umbra::ext::ffmpeg`, routes FFmpeg's messages, and
libaom's through it, into the log and logs its version, license and
configuration (`ffmpeg.h`), and writes a movie (`movie.h`): it opens an
MP4 file with one AV1 stream, given a size, a sample aspect ratio, a frame
rate, the color description and the HDR10 static metadata, encodes the
10-bit Y′CbCr 4:2:0 pictures appended to it with libaom at constant
quality, and finishes it, into a temporary file renamed over the movie's.
`umbra::movie` (`src/movie/`) computes the pictures and the metadata it
writes.
FFmpeg is linked as its shared LGPL libraries, libavcodec, libavformat and
libavutil, and libaom through libavcodec
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).

Rules:

- Bridges and the render delegate (`src/delegate/`) are the only targets
  built with `-frtti` and `-fexceptions`.
- Bridges and the render delegate are the only targets with default
  visibility in Release: the library's classes live in its shared objects,
  which hold subclasses outside umbra's LTO unit and the type_info that RTTI
  compares, so LTO must not devirtualize their calls nor umbra keep its own
  copy of their type_info.
- A bridge is the only code that includes the headers of its library,
  except OpenUSD's, which the render delegate includes too, and Embree's,
  which the CPU device includes too. Imath, the math framework, has no
  bridge: every module includes it
  (`docs/adr/0019-imath-is-the-math-framework.md`).
- Its public headers expose only umbra types, never the library's, except
  the OpenUSD bridge's `stage.h`, which hands the render delegate the stage
  it opens, the Embree bridge's `owners.h`, `errors.h`,
  `conversions.h` and `nonblocking.h`, which the CPU device builds and
  traces its BVHs with, and the CUDA and OptiX bridges' headers, which take
  and hand the GPU module the types of CUDA and OptiX.
- Every exception the library may throw is caught inside the bridge and
  returned as `std::expected` with the core error type, except by the CUDA
  and OptiX bridges, whose libraries throw nothing and whose errors are
  messages, as those of the GPU module they are linked into.
