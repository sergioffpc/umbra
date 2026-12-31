# Movies are encoded by FFmpeg with libaom, as HDR10 AV1 in MP4

This decision revises docs/adr/0001-onetbb-thread-pool.md on the threads a
movie is encoded on. It is revised by
docs/adr/0030-a-run-writes-into-its-own-directory.md. Under ADR 0030,
`umbra encode` reads the stage's render settings to find each product's
frames in the run's directory. It writes `<product>.mp4` there, with no
pattern and no `-o`.

Revised by docs/adr/0084-color-samples-lie-on-the-top-left-pixel.md. A movie's
color samples lie on the top left pixel of their block, and the file says so.

Revised by docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md. A movie
is named `<scene>-<product>.mp4`. It may show frames that are not finished, and
the date and time of the encode are then in its name.

Revised by docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md. A movie's name holds no date and time: it is always
`<scene>-<product>.mp4`. A movie that exists is replaced only with
`--overwrite`.

umbra renders a run of frames into one OpenEXR file per frame and render
product. Those frames hold scene-linear ACEScg
(docs/adr/0007-spectral-rendering-from-acescg.md). They are right for
compositing, and wrong for watching. A movie is what a person plays: one
file, in a format every player and browser reads. This decision settles how
umbra turns its frames into a movie.

## A movie is encoded from frames, never from the stage

```
umbra encode shot.####.exr -o shot.mp4 [--layer=<name>]
```

`umbra encode` encodes a sequence of OpenEXR files that umbra wrote into one
movie. `####` stands for the zero-padded frame number. The command never
reads the stage. The frames on disk are the input. So a movie can be
encoded again, with another layer, without rendering anything.

The movie is AV1 video in an MP4 container. AV1 is royalty-free. Its
compression at a given quality is among the best of the codecs that
players, browsers and operating systems decode. MP4 is the container
they all open. The suffix of `-o` must be `.mp4`, so the file's name never
disagrees with its contents.

## FFmpeg muxes, libaom encodes

FFmpeg's libavcodec and libavformat drive the encoder and write the MP4.
libaom, the reference encoder of AV1, encodes. Both are C libraries behind
a thin bridge in `src/ext/ffmpeg`
(docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). Both are built
as submodules pinned to their release tags.

## FFmpeg is LGPL, linked as shared libraries

FFmpeg is LGPL-2.1-or-later. It becomes GPL when built with
`--enable-gpl`, and unredistributable with `--enable-nonfree`. umbra
builds it with neither. umbra links it as shared libraries (`libavcodec`,
`libavformat`, `libavutil`), so a user can replace them, as the LGPL
requires. The release image ships:

- the `.so` files of FFmpeg and libaom;
- their license texts, in `/opt/umbra/share/licenses/`;
- FFmpeg's corresponding source, or a written offer for it.

`LGPL-2.1-or-later` joins the license allow-list for FFmpeg only. The check
of the versions manifest refuses it for any other submodule. Every other
dependency stays under the permissive licenses of the allow-list. libaom is
BSD-2-Clause, with the royalty-free patent license of the Alliance for Open
Media.

## The movie is HDR10

A render holds light far brighter than a screen's white, and HDR screens
show much of it. The movie keeps it, as HDR10:

- **Color.** OpenColorIO converts each frame from ACEScg to the OCIO
  display `Rec.2100-PQ - Display` through the view
  `ACES 2.0 - HDR 1000 nits (P3 D65)`. It uses the config that `$OCIO`
  names, or OpenColorIO's built-in `cg-config-latest` when `$OCIO` is not
  set. The view's tone scale maps the scene's light to at most 1000 nits,
  within the P3-D65 gamut. That display encodes the result with the PQ
  transfer function (SMPTE ST 2084).
- **Samples.** Frames are encoded as 10-bit Y'CbCr 4:2:0, with the BT.2020
  non-constant-luminance matrix, in limited range. The AV1 stream's color
  description and the MP4's `colr` box flag the BT.2020 primaries, the PQ
  transfer and the matrix. So players never guess them.
- **Static metadata.** The mastering display (SMPTE ST 2086) is the view's:
  P3-D65 primaries, a D65 white point, and luminances from 0.0001 to
  1000 nits. MaxCLL and MaxFALL (CTA-861.3) are the brightest pixel and the
  brightest frame average of the movie. umbra measures them over the
  transformed frames in a first pass, then writes them in the second. No
  value is assumed. The MP4 carries them as its mastering display and
  content light level boxes.

On an SDR screen, a player tone-maps HDR10 itself, as well as that player
is able to.

## The frame rate comes from the frames

The rate is never guessed, and there is no option for it. A rate that
disagreed with the stage would play the motion blur and the animation at a
speed nobody rendered.

`umbra render` writes OpenEXR's standard `framesPerSecond` attribute into
every render product, beside the `frame` attribute it already writes. The
attribute is a rational holding the stage's `timeCodesPerSecond`. That rate
maps the stage's time codes to seconds, and so to its shutter.
`umbra encode` takes the movie's rate as `framesPerSecond` divided by the
spacing of the frames' `frame` values. Frames rendered with `--step=2` from a stage
of 24 time codes per second make a movie of 12 frames per second.

`umbra encode` fails, before it encodes anything, when:

- a file lacks `framesPerSecond` or `frame`;
- the files' rates differ;
- the frames are not evenly spaced. The error lists the missing frames.

## Quality is constant, with no options

libaom encodes at constant quality (`end-usage=q`). It uses a fixed
`cq-level` and `cpu-used` documented in the README, `row-mt`, and every
hardware thread. Those threads are libaom's own. They are an exception to
the single oneTBB pool of docs/adr/0001-onetbb-thread-pool.md.
`umbra encode` renders nothing, so no pool of umbra's competes with them
for the CPU. A movie of umbra's is for watching renders, at a quality where
artifacts do not show. A quality setting would add a choice whose right
answer is the same for every render.

## The picture is the display window

The video frame is the display window of the frames, with black where it
lies outside their data window. The pixel aspect ratio becomes the stream's
sample aspect ratio. Nothing is resized. 4:2:0 needs an even width and
height, so encoding fails on odd dimensions. It also fails on a display
window or a pixel aspect ratio that changes between frames.

## The layer is the denoised color

A movie shows one render var. By default it is `denoisedColor` when the
files have it, and `color` otherwise. `--layer=<name>` picks another one.
An unknown layer is a usage error.

## Considered options

- **SVT-AV1** instead of libaom. It encodes faster at the same quality on
  many cores. But its license, BSD-3-Clause-Clear, is not on the
  allow-list. libaom, the reference encoder, writes a conforming AV1 stream
  through the same FFmpeg interface.
- **libaom with a muxer of its own.** libaom writes AV1 streams. Its own
  tool, `aomenc`, writes IVF and WebM files, not MP4. Writing the MP4 boxes
  of AV1 (ISO/IEC 14496-12 with the AV1-in-ISOBMFF binding), its color and
  its HDR metadata would be a muxer of umbra's to maintain.
- **minimp4**, a muxer of one header. It writes H.264 and H.265, not AV1,
  and no HDR boxes.
- **An `ffmpeg` command in the README** instead of a command of umbra's.
  The user would need an `ffmpeg` built with libaom and OpenColorIO. The
  user would apply the ACES 2.0 view by hand and measure MaxCLL and MaxFALL
  elsewhere. The user would also type the frame rate, which is the guess
  this decision rules out.
- **SDR** (Rec.709, 100 nits). It clips or compresses every highlight above
  diffuse white, which is most of what a path tracer's light is. HDR10
  screens show the highlights. Players tone-map HDR10 for SDR screens.
- **`--fps`.** A second source of the rate, which can disagree with the
  stage's.
- **Bitrate targets.** A bitrate fits delivery over a network. Renders
  differ too much in content for one bitrate to give one quality. Constant
  quality gives every frame the bits it needs.

## Consequences

- The release image grows by FFmpeg's shared libraries and libaom, their
  licenses and FFmpeg's source or the offer for it. The SBOM lists both.
- FFmpeg is the one dependency under a copyleft license that umbra links.
  Building it static, or with `--enable-gpl`, would break the release's
  license. The allow-list check limits LGPL to its path.
- `umbra render` writes `framesPerSecond`. Frames rendered before it did
  cannot be encoded, and are rendered again.
- Encoding runs on the CPU only, at libaom's speed. That is slower than a
  hardware encoder.
- The colors of a movie follow the OpenColorIO config. A config that lacks
  the OCIO display or the view is an error, which names both.

### Amended: the deps image reads movies with ffprobe

A developer reads a movie `umbra encode` wrote with ffprobe: its codec,
size, rate, frame count and color metadata. The dependency build makes
ffprobe with FFmpeg's libraries, as it makes oiiotool with OpenImageIO's. It
installs it into `/opt/umbra/bin`, which no release image copies: the
release takes only the libraries umbra loads.

ffprobe reads with the MOV demuxer and the AV1 parser, which `libavformat`
and `libavcodec` now carry beside the MP4 muxer. The demuxer brings the
AC-3 parser it needs. umbra never calls them.
They add a little code to the release's libraries, under the same LGPL.
ffprobe decodes no frame: an AV1 decoder would add far more code, for a
view of the pixels that tev gives of the frames already.

A second build of FFmpeg, for ffprobe alone, would have kept the release's
libraries as they were. It would have been a second configure of the same
source, kept in step by hand, and a revision of
docs/adr/0018-prebuilt-tools-of-the-deps-image.md.
