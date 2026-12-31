# movie

How the frames of a render become a movie. A render of an animation gives many
images, one OpenEXR file for each frame. They hold light that no screen can
show, and no player opens them as one animation. This module makes one MP4 file
of them, in HDR10 and compressed with AV1, for people to watch
([ADR 0028](../../docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md)).

## From frames to a movie

1. **Check.** The module reads the headers of the files. They have to be the
   frames of one animation: the same size, the same rate, evenly spaced, and
   none missing. Each has to have the layer that the movie shows, with the
   channels R, G and B. From the rate and the spacing it finds how fast the
   movie plays.
2. **Measure.** It reads each frame and tone-maps it, which squeezes its light
   into what a screen can show. It measures how bright the pictures get, since a
   player needs to know. The two measures are MaxCLL and MaxFALL.
3. **Encode.** It reads and converts each frame again, turns it into the
   numbers that a movie stores, and compresses it into the movie.

`umbra encode` calls the module. Before the three steps, it plans each movie.
The module `directory` finds which files are the frames of which product
(`include/umbra/coordinator/directory/product_frames.h`). This module names the
movie, chooses the layer that it shows, and refuses a movie that exists unless
`--overwrite` is given (`movie_plan.h`). The layer is `umbraDenoise` when
every frame of the product has it, and the color when none has. A product with
it in some frames only is refused, unless `--layer` names the layer. `umbra encode` checks the frames of
every movie before it encodes the first one. A stop token stops an encode
before its next frame, and leaves no temporary file.

After the movies, `umbra encode` writes their figures into `stats.encode.json`,
in the settings' directory: the frames, the rate, the size, MaxCLL, MaxFALL and
the time of each (`encode_stats.h`). `umbra stats` reads it back.

## The module

It depends on these modules of `base`:

- `core`, `diagnostic`, `math` and `quantity`;
- `umbra::base::bridge::json`, the bridge to the JSON library, which writes and
  reads the figures of the movies;
- `umbra::base::bridge::oiio`, the bridge to OpenImageIO, which reads the
  frames;
- `umbra::base::bridge::ocio`, the bridge to OpenColorIO, which tone-maps them;
- `umbra::base::bridge::ffmpeg`, the bridge to FFmpeg and libaom, which writes
  the movie.

Public headers (`include/umbra/movie/`):

- `encode.h`: `ReadSequence`, which checks the frames, and `Encode`, which makes
  the movie, and stops when its stop token asks it to. This file owns what a
  movie is, how fast it plays, and tone mapping. It holds what is the same for
  every movie: the display and the view of OpenColorIO, and the quality and the
  speed of the encoder.
- `hdr10.h`: the numbers that a movie stores for a picture, and how bright the
  movie gets. This file owns chroma subsampling, which keeps one color for each
  block of 2 × 2 pixels, where that color lies, and how MaxCLL and MaxFALL are
  measured.
- `encode_stats.h`: `EncodedMovie`, the figures of a movie that was written,
  and `WriteEncodeStats` and `ReadEncodeStats`, which write and read
  `stats.encode.json`. This file owns what the file holds.
- `movie_plan.h`: `PlannedMovie`, a movie to encode. This file owns the name
  of a movie (`ProductStem`, `MovieName`) and the layer that it shows:
  `DefaultLayer` finds a product's color layer, and `ChooseLayer` chooses, once
  for a product, between the layer `umbraDenoise` and the color, from the
  headers of all its frames. `CheckMovieFile` refuses two products that would make the
  same movie, and `CheckNoMovieExists` a movie that exists already, in the
  words of `OverwriteToEncodeAgain`.

The tests are in `tests/movie/`.
