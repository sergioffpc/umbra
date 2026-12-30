# A crop renders a rectangle of the image for one run

This decision revises two others:

- docs/adr/0030-a-run-writes-into-its-own-directory.md. A run with `--crop`
  writes into a run directory of its own, whose name follows the frames with
  the crop: `<root>/<scene>/<settings>/<frames>.crop-<W>x<H>+<X>+<Y>/`.
- docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md. `--crop`
  is the second option, after `--root`, that chooses the run directory. The
  contents of that directory still decide what the run does.

It is decided and not built (#1527).

## Why

Someone who adjusts one detail, such as the reflection in an eye, waits for the
whole image at each try. umbra already renders a part of an image when the
scene asks for it: it honors `dataWindowNDC` on the render settings and on the
render products. But that takes an edit of the stage for each try, in
fractions of the image rather than in pixels, and the edit has to be undone
before the final render.

A lower resolution or fewer samples are faster too, and both hide the detail
being adjusted.

## The decision

`umbra render` takes `--crop=<W>x<H>+<X>+<Y>`. The run renders that rectangle of
the image, for that run alone, and leaves the stage as it is:

- **The rectangle is in pixels of the render settings' resolution.** `W` and `H`
  are its width and height, at least 1. `X` and `Y` are its left and top pixel,
  counted from the top left of the image, as an image viewer counts them. The
  form is that of oiiotool's `--crop`, where the image is inspected after. An
  offset may be negative, as in `256x256-16-16`, to reach the overscan of a
  product that has one. A malformed crop is a usage error.
- **The crop becomes a window in NDC**, the fractions of the image that
  `dataWindowNDC` holds. So it fits every product, whatever its resolution. A
  product of another resolution renders the pixels whose centers lie in that
  window.
- **Each product renders the part that its own data window and the crop both
  cover.** The crop is then always a part of the full render, with the pixels
  that the full render has. A product that the crop leaves without a pixel does
  not render in that run, and umbra warns with one line. A run whose products
  all lose every pixel is refused before anything renders, `--dry-run`
  included. The error names the crop and the resolution.
- **The image keeps its place.** The EXR keeps the full resolution as its
  display window and the crop as its data window, so the crop lies over the
  full image in a viewer. tev shows it as it renders, as it shows any data
  window.
- **A cropped run has its run directory**:
  `output/shot010/final/1-24.crop-256x256+812+440/`. A crop never writes into
  the directory of the full render, and never resumes it. Two crops of other
  rectangles never meet either. The same command with the same crop goes back to
  the same directory, and resumes its checkpoint. `umbra encode` takes no
  cropped run into a movie, since the name does not read as frames.
- **The learning phase of path guiding sees the whole image.** It traces the
  data windows that the products have without the crop. A 256 × 256 crop of a
  4K image gives the learning phase 256 pixels of its small image, about 4 000
  paths, too few to train a field. The whole image gives about 32 000 pixels,
  about 500 000 paths, which costs less than 1 % of rendering the crop at 1024
  samples per pixel. So the crop renders with the field of the full render, and
  with its noise.
- **A pixel of the crop has its value in the full render**, up to the rounding
  of floats, in every var that is not denoised, without path guiding. A pixel
  keeps its coordinates whatever the data window, and the sampler takes each
  pixel's key from its coordinates. The denoiser blends neighbors, and a pixel at
  the crop's edge lacks some of them. A learning phase is random, so a guided
  frame learns another field in each run. A test compares a crop that is
  aligned neither to image tiles nor to the blocks of 8 × 8 with the full
  render.
- **`--dry-run` says the crop.** Its line of JSON holds
  `"crop": "256x256+812+440"`, or `null`, and the run directory with its suffix.
- **Every render node renders the crop**, also one that joins later. The crop
  travels on the wire to each of them. A cluster runs one build, so this is a
  change inside the protocol
  (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md).

Adaptive sampling decides for blocks of 8 × 8
(docs/adr/0097-adaptive-sampling-is-decided-by-the-holder-of-a-zone.md). A
block that the crop cuts decides from part of its pixels, and may stop at
another pass than in the full render. Issue #233, which builds adaptive
sampling, settles whether the blocks are aligned to the image.

## Considered options

- **`dataWindowNDC` in the stage, or in a layer over it.** It works, and takes
  an edit for each try, in fractions rather than pixels.
- **The crop in fractions of the image**, as `dataWindowNDC`. It fits products of
  other resolutions by itself. But no viewer shows fractions, and UsdRender
  counts y from the bottom while the EXR counts it from the top.
- **Other forms of the rectangle**: `x,y,w,h`, two corners, or two ranges as
  `--frames` writes one. In `x,y,w,h`, a position and a size swapped still parse,
  and render another place. Two corners make an error of one pixel easy.
- **The crop replaces a product's own data window.** The crop could then hold
  pixels that the product never renders in the full render, and lose the
  overscan that a later step of lens distortion needs.
- **A subtree for crops**, `<settings>/crops/<crop>/<frames>/`. It reserves a
  name in the settings' directory, and adds two levels.
- **A crop needs `--root`.** It needs no new name, and asks for a decision at
  each try.
- **The learning phase sees the crop alone.** It is faster, and trains on too
  few paths to guide.
- **The crop is widened to whole blocks of 8 × 8**, so that adaptive sampling
  stops as in the full render. The rectangle is then not the one asked for.

## Consequences

- `apps/umbra/README.md` documents `--crop` and `dataWindowNDC`.
- The run directory's name may carry a crop, and the code that reads run
  directories tells such a name from a range of frames.
- The coordinator node and every render node compute the same data window of
  each product from the stage and the crop.
- A checkpoint of a cropped run resumes only with the same crop: a resumed
  product whose data window has another size is refused already.
