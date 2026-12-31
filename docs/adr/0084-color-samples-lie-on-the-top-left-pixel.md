# Color samples lie on the top left pixel of their block

This decision revises docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md.
ADR 0028 encodes 10-bit Y'CbCr 4:2:0, which keeps one Cb and one Cr for each
block of 2 × 2 pixels. It did not say which place in the block they stand for,
and neither did the movies.

## Why

A player gives every pixel a color again. It takes the colors between two
samples from both, so it has to know where each sample lies. Each Cb and each
Cr was the plain mean of the four pixels of its block. So it lay at the block's
center. The AV1 stream left the position unknown, and a player had to guess.

No guess was right. AV1 can state two positions. One is the block's top left
pixel (`CSP_COLOCATED`), and the other is halfway between the two pixels of the
left column (`CSP_VERTICAL`). The center is neither. So a player shifted the
colors by half a pixel in one direction at least.

## The decision

- **Position.** Cb and Cr lie on the top left pixel of their block. ITU-R
  BT.2020-2 says so in table 5: "The first (top-left) sample is co-sited with
  the first Y' samples." A movie has BT.2020's primaries and matrix, so its
  samples lie where BT.2020 puts them.
- **Filter.** Cb and Cr are filtered around that pixel, with the weights 1, 2
  and 1 across the columns, and the same across the rows. The weights are the
  same on both sides, so the color does not shift. At the picture's edge, the
  edge pixel repeats. A picture of one color gives the same codes as the plain
  mean.
- **The file says it.** The AV1 sequence header carries `CSP_COLOCATED`, and
  the MP4's `av1C` box repeats it. FFmpeg's libaom wrapper has no option for
  the position. The bridge sets it through `aom-params`, which passes libaom
  its own option `chroma-sample-position`.

## Considered options

- **The left column's middle, `CSP_VERTICAL`.** It is the position of most
  standard-range video. It needs a filter of three pixels in one direction
  only. BT.2020 puts the samples elsewhere.
- **The mean of the block, with a flag.** AV1 has no code for the center.
- **The top left pixel alone, with no filter.** The colors of the other three
  pixels would be lost. Thin colored lines would vanish from the movie, or
  flicker as they move.
- **A longer filter.** It keeps the colors a little sharper. It can also
  overshoot at an edge, and give a color outside the range of the two beside
  it. Three pixels in each direction are enough for one color in four pixels.

## Consequences

- A movie encoded again has slightly different colors along its edges. MaxCLL
  and MaxFALL stay the same, since umbra measures them before the conversion.
- ffprobe gives `chroma_location=topleft` for a movie when it can decode AV1.
  The deps image's ffprobe decodes nothing, and gives `unspecified`.
- 4:2:2 and 4:4:4 stay out. The OpenEXR files are not subsampled, and nothing
  changes in them.
