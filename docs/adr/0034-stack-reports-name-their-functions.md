# Stack reports name their functions

This decision revises docs/adr/0033-diagnostic-signals-are-handled-in-process.md
on how a frame of the thread stacks, and of the crash report, is named.

umbra is built with hidden symbols (`-fvisibility=hidden`), so `dladdr`,
the only lookup the reports had, found no name for umbra's own frames: they
were written as an object and an offset alone, and a person who sent
SIGUSR1 to see where a render was stuck had to save the report and run
`llvm-symbolizer` from the very build that wrote it, which a worker, a
container and the release image do not have.

Each frame is now written with the function it lies in, demangled, and the
offset of the frame in that function, after the object and the offset in
the object, which stay as they were:

```text
  #13 0x77261625f7d7 (/opt/umbra/lib/libumbra-gpu.so+0x25f7d7) umbra::ext::cuda::Synchronize()+0x27
```

## How a frame is named

- **The name comes from Abseil's symbolizer**, `absl::Symbolize`, called
  inside the signal handler as the report is written. It reads the symbol
  table of the frame's object from its file (`.symtab`, which the debug and
  the release builds both keep, or `.dynsym` when the object has none, as a
  stripped dependency) and demangles the name with Abseil's own demangler.
  The address looked up is the one the report already uses: the
  interrupted instruction, or one byte before a return address, the call.
- **The offset comes from the unwinder**: the start of the function is
  that of its call frame information, which LLVM's libunwind finds for the
  address (`_Unwind_FindEnclosingFunction`). It is the symbol's value in
  every frame checked against `llvm-nm`. Code without call frame
  information, as ISPC's kernels, is named without an offset.
- **When the symbolizer finds no name**, the frame falls back to `dladdr`'s
  exported symbol, as before, or to no name at all. A symbol is taken only
  when the address lies within its size, so a frame of a stripped library
  outside its exported functions stays unnamed: no name is better than a
  wrong one.
- **A name is never cut.** It is written from a buffer of 1 KiB. Abseil
  demangles into a buffer of its own of 1 KiB and leaves a name that does
  not fit there mangled; a mangled name too long for the report's buffer,
  which Abseil would cut, is left out.
- **`absl::InitializeSymbolizer`** is called by `PrepareStackTraces`,
  outside any handler, with the program's path, and one lookup is made
  there, so that the symbolizer's arena, its map of the objects and its
  cache exist before the first report.

Both reports name their frames through the stack-trace code they share
(`apps/umbra/stack_trace.h`). The stack walk, the request each thread
answers, the `objects:` list with the build IDs, and `llvm-symbolizer`,
which still adds files and lines from the debug info, stay as ADR 0033 and
CONTRIBUTING.md describe them.

## What Abseil was checked to do

Abseil 20260817.0, `absl/debugging/symbolize_elf.inc` and
`absl/base/internal/low_level_alloc.cc`:

- **No `malloc`.** The symbolizer's state, its map of the objects, its
  cache of names and its buffers live in Abseil's signal-safe arena,
  `LowLevelAlloc` over `mmap`. The arena's lock is a spin lock taken with
  every signal blocked, so a handler never interrupts the thread that holds
  it; another thread that holds it lets go within the allocation. Each
  lookup takes the cached symbolizer with an atomic exchange, or makes a
  second one when another thread has it. The calls it makes are `open`,
  `pread`, `read` and `close`, and `snprintf`, `memchr`, `memmove` and
  `strncpy`, which glibc implements without allocating or locking.
- **Objects loaded later are found.** The map of the objects is read from
  `/proc/self/task/<pid>/maps`, and read again when an address lies in no
  object of the map, so the GPU module, which umbra loads with `dlopen`, is
  named.
- **The demangler leaves out function parameters and template arguments**,
  as `<>`, and keeps the scopes, lambdas and `(anonymous namespace)`:
  `umbra::device::cpu::internal::RenderBatches()::$_0::operator()()::{lambda()#1}::operator()()`.
  The longest names of a debug build's report are about 110 characters.
  `llvm-symbolizer` gives the whole signature.
- **Its stack use is bounded**: the demangler's recursion stops at 256
  levels, and the buffers it reads into are small. A crash report on the
  64 KiB alternate signal stack names its frames.

## Cost

A report of 74 threads, on the debug build, whose `umbra` has about 2 MB of
`.symtab` and 12.5 MB of `.strtab`, takes about 0.2 seconds, from the
signal to its last line, within the three seconds that a thread has to
answer. Each name not in the cache scans the object's symbol table through
a buffer of 1 KiB; the threads of a pool share most of their frames, which
the cache keeps.

## Abseil, a new dependency

Abseil is a submodule, `third_party/abseil-cpp`, at an LTS release tag,
under the Apache License 2.0, built into the deps image as the other
dependencies, as shared libraries. Its install takes every library it
defines, so it is built whole; umbra links `absl::symbolize` alone, and the
17 libraries that it needs, and no others, go into a release. Nothing else
of Abseil is used.

## Considered options

- **Demangling outside the process with `c++filt`.** The reports are read
  where they are written, by a person who has no build at hand.
- **A `.symtab` reader of umbra's own, with Abseil's `Demangle` alone.**
  It would be the code Abseil's symbolizer already is, maintained by
  umbra.
- **A patch to LLVM's `ItaniumDemangle.h`.** Its `PODSmallVector` and
  `OutputBuffer` grow with `std::malloc` and `std::realloc`, which a
  handler cannot call.
- **A demangler copied into umbra.** The same code as Abseil's, without
  its updates.
- **Loading the symbol tables at startup**, outside any handler. It would
  cost memory for the life of every process, and miss the objects loaded
  later with `dlopen`, the GPU module among them.
- **Abseil's stack walk and failure signal handler** (`GetStackTrace`,
  `InstallFailureSignalHandler`). Abseil's walk follows frame pointers on
  x86-64, which umbra and its dependencies are built without, and starts
  from the handler, not from the registers the signal interrupted, which
  is what avoids the arm64 FEAT_FPAC fault of ADR 0033.

## Consequences

- A report names umbra's functions where it is written, in a terminal, a
  worker's log or a container's.
- The release image carries 17 small Abseil libraries, and the deps image
  builds one more dependency.
- A file and line still need `llvm-symbolizer` and the debug info of the
  build that wrote the report.
- A name that Abseil cannot demangle is written mangled.
