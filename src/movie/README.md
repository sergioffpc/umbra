# movie

The movie module encodes a sequence of umbra's OpenEXR frames into one HDR10
AV1 movie (`docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md`). It
decides which files make a sequence and at what rate the sequence plays. It
sets the color of the pictures, and runs the two passes that measure and
encode them. It reads the frames through `bridge::oiio`, converts their
colors through `bridge::ocio`, and writes the movie through
`bridge::ffmpeg`. It depends on `core`, `quantity`, `diagnostic`, `math` and
those three bridges. `apps/umbra` decides which frames belong to which
render product of a run (`apps/umbra/movies.h`).

Public headers (`include/umbra/movie/`):

- `encode.h`: `ReadSequence` and `Encode`.
  - `ReadSequence` reads the headers of a product's frames. Before anything
    is encoded, it checks that they form one sequence. Every frame has
    `frame` and `framesPerSecond`, and all share one rate. They share one
    display window and pixel aspect ratio, with an even width and height.
    The frames are evenly spaced, and the error lists any missing ones.
    Every frame has the layer the movie shows. The movie's rate is
    `framesPerSecond` over the time codes between two frames, an exact
    fraction: a `quantity::Rational`.
  - `Encode` reads each frame twice, through OpenColorIO's display
    `Rec.2100-PQ - Display` and view `ACES 2.0 - HDR 1000 nits (P3 D65)`.
    The first pass measures MaxCLL and MaxFALL. The second encodes the
    frames, with libaom's fixed cq-level and cpu-used: `kQuality` and
    `kSpeed`, each of its own type.
- `hdr10.h`: the movie's signal. It holds the decode of the PQ curve, and
  the conversion of a picture's PQ-encoded BT.2020 R′G′B′ into 10-bit
  Y′CbCr 4:2:0 in limited range. It measures MaxCLL and MaxFALL.

The module's tests are in `tests/movie/`.
