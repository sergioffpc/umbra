# umbra stats names the frames that stand out, by rules with a threshold

The maintainer decided this on 2026-12-31, in the triage of #1605. It is built
(#1708).

This decision revises
docs/adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md.
The frames to look at gain two findings, each by a rule with a threshold: a
frame almost black, and a frame much brighter or darker than both its
neighbors. The finding of dropped samples becomes relative to the run: when
most frames drop some, only the frames far above the others are named. The
coordinator measures the mean luminance of each product's `color` when it
writes the frame, beside the count of its lit pixels.

## Why

The rules of ADR 0102 have no threshold, and some faults pass them. A light
switched off by mistake can leave a few pixels lit, as a reflection or a light
seen by the camera, and the frame is not black. A frame can flash brighter or
darker than the frames around it, as when a light or a texture is lost for one
frame. And a shader that gives not a number in a few pixels of every frame makes
every frame drop samples: the section then names 20 frames and counts the rest,
and the one frame that dropped a hundred times more is lost among them.

## The decision

- **The thresholds are constants of the code.** No option of `umbra stats` and
  no attribute of the stage sets them. A finding is a warning, and a threshold
  that misses a dark shot costs a few lines to read. Making the rules depend on
  the stage would ask whoever builds the scene to know them.
- **Almost black.** A product is almost black when at least 1 pixel of its
  `color` holds light, and fewer than 1% do: its `lit_pixels` is below 1% of
  its `pixels`. *Black*, with no pixel lit, stays as ADR 0102 decides, so a
  product is never both. As with *black*, a frame whose every product with a
  count is almost black says only `almost black`.
- **The mean luminance.** When the coordinator writes a frame, it measures the
  mean luminance of each product's `color`, in the same read of memory that
  counts its lit pixels. The luminance of a pixel is the Y of its ACEScg color:
  how bright the eye sees it. The report of the frame keeps the mean beside the
  product's `lit_pixels`. The schema stays 1: the report gains a field. Only
  `color` is measured, for the reason ADR 0102 gives for the count.
- **A jump of brightness.** A product of a frame jumps when its mean luminance
  is at least 2 times that of the same product in both neighboring frames, or
  at most half of it in both. A factor of 2 is one stop, a change anyone sees in
  a movie, and far above what the noise of sampling moves the mean of millions
  of pixels. The neighbors are the frames before and after it in the run, and
  both must have a report with a mean. So the first and the last frame, and a
  frame next to a missing one, are never judged. A comparison where a mean is 0
  or below is skipped: that frame is black or almost black already.
- **A cut is not told apart.** At a cut between two frames, the frame after the
  cut differs from the one before it, and looks like the one after it, so it is
  not 2 times brighter than both. Only a shot of one frame between two cuts
  would jump, and it deserves a look. A stage is most often one shot, so a run
  seldom holds a cut at all.
- **Dropped samples, relative to the run.** A frame is named for dropped samples
  when it dropped at least one sample as not a number or infinite, and the
  median over the run's frames is 0 or its count is at least 10 times the
  median. When the median is 0, which is most runs, nothing changes from
  ADR 0102. When it is not, more than half the frames drop samples, and the
  section opens with a line that says so, and names only the frames far above
  it. The median is taken over the frames that the section reads. For an even
  number of frames it is the lower of the two middle counts, so that a run of
  one frame that drops and one that does not has a median of 0.
- **A frame shown alone**, as with `--frame`, has no neighbors and no run: it
  is never judged for a jump, and its dropped samples are named as ADR 0102
  names them.
- **The text** keeps one line per frame, with its findings joined by `; `:

  ```text
    frames to look at: 3 of 240
      most frames drop samples: median 12 per frame
      frame 47    almost black in beauty.exr (0.3% of pixels lit)
      frame 112   2.6× brighter than its neighbors in beauty.exr
      frame 113   1,204 samples dropped as NaN or infinite (most on gpu1)
  ```

  The factor of a jump is always 2 or more, and the word says its way: `3.1×
  darker` is a third of the brightness.
- **The JSON** gives the two findings their own `kind`:

  ```json
  {"kind": "almost_black", "product": "beauty.exr", "lit_fraction": 0.003}
  {"kind": "brightness_jump", "product": "beauty.exr", "direction": "brighter", "factor": 2.6}
  ```

  `dropped_samples` keeps its form. `totals` gains `dropped_samples_median`,
  the median of the frames' dropped samples.
- **A report with no mean**, as one of a run made before this decision, gives
  its frame no jump, and is no neighbor to judge a frame by. Its other findings
  stand.

## Considered options

- **Areas of one flat color**, as where a texture is missing. Such an area is a
  property of where the pixels are, which no figure per product holds, and a
  sky or a wall is one too. It moved to #1704.
- **A frame almost black by its mean luminance**, below a fixed value. It would
  also find a frame lit everywhere and very faintly, but it would name every
  frame of a night shot. A faint frame among bright ones is a jump of
  brightness already.
- **Thresholds that `umbra stats` takes as options, or that the stage sets.**
  An option can be added when a real shot asks for one.
- **A jump against one neighbor.** It would name the first frame after every
  cut, and every frame of a fade.
- **The cuts read from the range of frames that `umbra denoise` takes.** It
  would tie `umbra stats` to a denoise that may not have run, and add nothing
  that the rule of both neighbors does not give.
- **Dropped samples marked far above the median, and still named for any
  count.** Every frame of a noisy run would still be named or counted, and the
  one that matters would not stand out.
- **Dropped samples left to the rule with no threshold.** The same: the user
  sees the counts, and not which one is out of place.

## Consequences

- The report of a frame gains, for each product, the mean luminance of its
  `color`.
- `apps/umbra/README.md` documents the two findings, the rule of dropped
  samples relative to the run, and their JSON.
- The glossary's *Frame to look at* no longer says that its rules have no
  threshold.
