# umbra stats names the frames to look at, from figures their writer measures

The maintainer decided this on 2026-12-30, in the triage of #1550. It is decided
and not built.

Revised by
docs/adr/0106-umbra-stats-names-the-frames-that-stand-out-by-rules-with-a-threshold.md.
A frame almost black and a jump of brightness from both neighbors join the
findings, by rules with a threshold, and dropped samples are named against the
run's median. The coordinator also measures each product's mean luminance.

This decision revises docs/adr/0073-umbra-stats-shows-a-runs-report.md and
docs/adr/0080-umbra-stats-draws-a-runs-frames.md. Under the spread of the
frames' times, `umbra stats` names the frames that deserve a look: a frame that
is black, a frame that dropped samples, and a frame that a device sat out. The
coordinator counts the pixels of each product that are not 0 when it writes the
frame, so that `umbra stats` reads no image.

## Why

One bad frame in a sequence is found by watching the movie, often by the wrong
person. A frame can be black, or lose part of its samples, while its task ended
with success and its file is there. `umbra encode` refuses a frame that is
missing or not finished, and nothing names a frame that is there and wrong.

`umbra stats` already finds every run of a scene's settings
(docs/adr/0081-umbra-stats-takes-the-scene.md), reads the report of each frame,
and names the frames whose time stands out. The report of a frame already holds
the samples each device dropped as not a number or infinite, and whether a
device sat the frame out. It does not say what the image holds.

## The decision

- **`umbra stats` shows the frames to look at**, in a section under the frames
  whose time is over 1.5 times the median. Each frame with a finding has one
  line, with all its findings. A run with none shows `none`.

  ```text
    frames to look at: 3 of 240
      frame 47    black in beauty.exr
      frame 112   1 204 samples dropped as NaN or infinite (most on gpu1)
      frame 113   gpu0 sat out; 30 samples dropped as NaN or infinite (most on cpu0)
  ```

- **Three findings, each by a rule with no threshold:**
  - *black*: every pixel of a product's `color` is 0. The line names the
    products, or says only `black` when every product of the frame is black;
  - *samples dropped*: the frame dropped at least one sample as not a number or
    infinite, with the count and the device that dropped the most;
  - *sat out*: a device sat the frame out, as its memory was too small.
- **The first 20 frames are named**, and the rest counted, as `umbra encode`
  lists the missing frames. A fault is worth seeing in every frame, so the limit
  is above the 8 frames that the list of slow frames names.
- **A finding is a warning.** The exit status of `umbra stats` does not change.
  Only the user knows whether a frame is a fault or the shot.
- **`--json` gives each frame a list `findings`**, so that a script does not
  apply the rules again.
- **The coordinator measures the image.** When it writes a frame, it counts the
  pixels of each product's `color` that are not 0, from the film it holds, and
  the report of the frame keeps the count beside the product's `pixels`. The
  schema stays 1: the report gains a field. `umbra stats` reads the reports and
  no image, so it stays quick, and needs no OpenEXR.
- **Only `color` is counted.** A denoiser takes noise out of an image: a black
  `color` gives a black `umbraDenoise`, and a `color` that is not black does not
  turn black. `umbra denoise` counts nothing, and leaves the report as it is.
- **A frame whose report has no count**, as one of a run made before this
  decision, gets no *black* finding. Its other findings stand.
- **`umbra encode` and penumbra do nothing with the findings.** The user runs
  `umbra stats` before the movie is made. A rule that only warns does not queue
  a frame again.

## Considered options

- **The check in `umbra encode`**, which reads every frame. It comes only when a
  movie is made, the last step, and `umbra encode` reads the files and not the
  reports.
- **A command of its own.** A fifth command that finds a scene's frames, beside
  `umbra render`, `umbra encode`, `umbra denoise` and `umbra stats`.
  `umbra check` is taken by
  docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md,
  which checks a scene before it renders.
- **A mode of `umbra check`.** It would join a check before the render, which
  syncs the scene through Hydra, with a check of the frames on disk after it.
- **`umbra stats` reads the images.** It works for any run, but reading the
  `color` of 240 frames at 4K or 8K takes a minute or two, and ties
  `umbra stats` to OpenEXR.
- **A frame is black when almost all its pixels are 0**, as a frame with a few
  bright pixels left. It needs a threshold, as do a jump of brightness from the
  neighboring frames, areas of one flat color, and a count of dropped samples
  far above the other frames'. Those findings, and how a cut is told from a
  fault, are left for later.
- **penumbra runs the check as the last step of a job**, and queues a frame
  that fails again. A rule that only warns would render frames again that are
  the shot.

## Consequences

- The report of a frame gains, for each product, the count of the pixels of its
  `color` that are not 0.
- `apps/umbra/README.md` documents the section, its findings and their JSON.
