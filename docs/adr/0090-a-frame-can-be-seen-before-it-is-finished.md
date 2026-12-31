# A frame can be seen before it is finished

This decision revises seven others:

- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md. Each unfinished frame has
  a checkpoint file of its own, and several frames may have one. A suspend also
  writes the images of the frame in progress. A cancel deletes nothing.
- docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md. A movie may show
  frames that are not finished, and its name says so.
- docs/adr/0030-a-run-writes-into-its-own-directory.md. The checkpoints and the
  movies have other names. `umbra encode` no longer refuses a run that has not
  completed, as long as every frame has its image.
- docs/adr/0036-frames-render-one-after-another.md. A frame may stop before its
  last pass, and the next frame then starts.
- docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md. The files
  of each frame say how far that frame is.
- docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md. There is
  one more exit status, 3.
- docs/adr/0056-a-tasks-run-directory-decides-its-state.md. The checkpoints that
  penumbra looks for have other names.

Revised by docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md. A movie's name holds no date and time, whether its frames are
finished or not.

## Why

Frames render one after another, each to its last pass. A mistake in the motion
of frame 200 shows once 199 frames have rendered in full, which may be days
later. What an animator or a supervisor needs first is the whole sequence, with
some noise. That costs a small part of the final render.

Rendering a preview with other settings gives such a sequence. But all its work
is then thrown away, and the preview is of another render than the final one.
The passes of a frame are numbered, and each computes the same whenever it runs.
So the first passes of the final render can be the preview.

The checkpoint already holds a frame that has some of its passes. Two things
were missing: a way to stop every frame at a pass, and an image to look at.

## What the files of a frame say

| Files of the frame in the run directory | The frame is | A resume |
| --- | --- | --- |
| none | not started | renders it from its first pass |
| a checkpoint, no image | in progress, with nothing to see | goes on from the checkpoint |
| a checkpoint and its images | in progress, with images to see | goes on from the checkpoint, and replaces the images |
| the images of all its products, no checkpoint | finished | skips it |

A checkpoint says that work is missing. An image says that there is something to
see. The two are independent, so a frame may have both.

- **Each frame has its own checkpoint.** It is `checkpoint.<frame>`, numbered as
  `stats.<frame>.json` is, and `checkpoint` at the default time. The checkpoint
  that a run writes every 15 minutes is the same file.
- **An unfinished image has the name of the final one.** It is the same render
  product, from the same scene, with fewer passes. It goes through the same
  steps, denoising included. So everything that reads the images of a run finds
  it. The checkpoint beside it is what tells it from a final image, and its
  header holds the number of its passes (`umbra:passes`). The pixels of an
  image may hold different numbers of passes, since a zone of image tiles
  holds passes of its own (ADR 0088). `umbra:passes` is then the smallest
  number of passes that any pixel holds, 0 when a pixel holds none. An image
  is written as soon as one pixel holds a sample.
- **The checkpoint is always written before an unfinished image.** So a crash
  between the two never leaves an unfinished frame that looks finished.
- **An image is written at three moments only**: when the frame is finished,
  when it reaches the pass of `--to-pass`, and when the run suspends. A crash
  may come between the checkpoint and the images of such a moment. The next run
  then writes them from the checkpoint.
- **Some images of a frame, and no checkpoint**, is a frame that has not
  started.
- **The checkpoint of a finished frame waits for another.** It holds the
  identity of the run, and a directory with images and no checkpoint is refused.
  So it is deleted once another unfinished frame has a checkpoint, or once the
  run has completed. The next frame gets one at once for this, before it has a
  pass. The stats file of the finished frame is written before, so that a run
  killed in between still writes it when it resumes.

There is no handling of a run directory in the earlier format. Every resume
demands the build that wrote the checkpoint.

## `--to-pass=<pass>`

- Each frame, in order, renders the passes `[0, N)` of each product, and the run
  writes its checkpoint and its images. N counts from the first pass:
  `--to-pass=256` after `--to-pass=64` renders 192 more.
- A product that has N passes or fewer ends at its own last pass. A frame whose
  products all do is finished.
- A frame that holds N passes already renders nothing. If its images are
  missing, or hold fewer passes than its checkpoint, they are written from the
  checkpoint.
- The same command without the option renders what is missing.
- The option is not part of the run's identity. It decides when a frame stops,
  and not what a pass computes.
- **A run that leaves a frame unfinished exits with 3.** The run did what it was
  asked, so it did not fail. It is not suspended either: the same command again
  would render nothing. A script has to tell it from 0, since the images are not
  final.

## Suspend and cancel

- **A suspend writes the checkpoint, and then the images** of the frame in
  progress. Somebody who stops a render often wants to see where it was. An
  image that cannot be written gives a warning, since the checkpoint has all the
  work. A product with no pass gets no image.
- **A cancel neither writes nor deletes anything.** It used to delete the
  checkpoint. A user who resumed a frame of many hours, and then cancelled the
  resume, lost all of it. Now a cancel loses what rendered since the last
  checkpoint, as a crash does. Whoever wants to start over removes the run
  directory.

## Movies

- `umbra encode` makes a movie when every frame has its image, whether or not
  some have checkpoints. It warns of how many frames are not finished.
- The name starts with the scene, `shot010-beauty.mp4`, so that movies of
  several shots can lie in one place.
- With an unfinished frame, the local date and time follow:
  `shot010-beauty-20261227154210.mp4`. So the movies of several reviews lie side
  by side, and the name without a time is always that of the finished one.

## Considered options

- **A name of its own for an unfinished image**, such as `beauty.0001.p64.exr`.
  Rejected. Every reader of the images would have to know both names, and old
  previews would stay behind. A supervisor's session in a compositor would point
  at files that the final render does not replace.
- **A render product of its own for the preview, in the scene.** Rejected. It
  would render the same passes twice, and the scene would say how it is
  reviewed.
- **Rendering all frames in rounds**, a few passes of each at a time. Rejected.
  Going back to a frame costs a sync and a commit each time, and a run would do
  it many times. With the option, the user chooses when it is worth it, once.
- **One checkpoint file for all frames.** Rejected. Each write would rewrite
  every frame. A sequence of 240 frames may have more than 100 GiB of
  checkpoints.
- **Images every 15 minutes, with the checkpoint.** Rejected. Denoising and
  writing take time from the coordinator node's machine, and `--display` already
  shows a render as it goes.
- **Exit status 0 for a run stopped at a pass.** Rejected. A script that then
  delivers the images would deliver noise.
- **Exit status 75.** Rejected. A scheduler that requeues on 75 would run the
  same command for ever.

## Consequences

- An unfinished sequence takes much more of the disk than its images. The run
  says how much before it starts.
- An image alone no longer says that its frame is finished. A program that
  waits for the images of a run has to look for the checkpoint too, or for
  `stats.<frame>.json`, which only a finished frame has.
- A cancelled run leaves its checkpoint, and the same command resumes it.
- penumbra passes no `--to-pass`. A task of its own never ends with 3.
