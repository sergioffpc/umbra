# movie

The encoding of a sequence of umbra's OpenEXR frames into one HDR10 AV1
movie (`docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md`): which
files make a sequence and at what rate it plays, the color of its pictures,
and the two passes that measure and encode them. It reads the frames
through `ext::oiio`, converts their colors through `ext::ocio`, and writes
the movie through `ext::ffmpeg`; it depends on `core` and those three
bridges. Which frames belong to which render product of a run is
`apps/umbra`'s (`apps/umbra/movies.h`).

Public headers (`include/umbra/movie/`):

- `encode.h`: `ReadSequence`, which reads the headers of a product's frames
  and checks, before anything is encoded, that they form one sequence:
  `frame` and `framesPerSecond` present and one rate, one display window and
  pixel aspect ratio, an even width and height, the frames evenly spaced,
  listing those missing, and the layer the movie shows. Its rate is
  `framesPerSecond` over the time codes between two frames, an exact
  fraction. `Encode`, which reads each frame twice, through OpenColorIO's
  display `Rec.2100-PQ - Display` and view
  `ACES 2.0 - HDR 1000 nits (P3 D65)`: first to measure MaxCLL and MaxFALL,
  then to encode it, with libaom's fixed cq-level and cpu-used.
- `hdr10.h`: the signal of the movie: the PQ curve and its inverse, the
  conversion of a picture's PQ-encoded BT.2020 R′G′B′ into 10-bit Y′CbCr
  4:2:0 in limited range, and the measurement of MaxCLL and MaxFALL. Its
  tests are in `tests/movie/`.
