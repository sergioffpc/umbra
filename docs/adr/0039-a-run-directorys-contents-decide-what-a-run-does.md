# A run directory's contents decide what a run does

Revised by docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md. The files
of each frame say how far that frame is. A resumed run skips the frames that are
finished, and goes on with each of the others from its own checkpoint. A cancel
deletes no checkpoint.

Revised by docs/adr/0098-a-crop-renders-a-rectangle-of-the-image-for-one-run.md.
`--crop` is a second option, after `--root`, that chooses the run directory. A
cropped run has a directory of its own, and its contents decide what it does.

Revised by docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md. `umbra encode` has `--overwrite`, and its refusal of a movie
that exists says to give it.

This decision revises:
- docs/adr/0023-phases-are-timed-and-reported.md: every run writes its
  stats report, one `stats.<frame>.json` per frame. `--stats` is gone.
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md: every run writes its
  checkpoint every 15 minutes. `--no-checkpoint` and
  `--checkpoint-interval` are gone. A run resumes whenever its run
  directory holds a checkpoint, without `--resume`.
- docs/adr/0030-a-run-writes-into-its-own-directory.md: a run directory
  that holds files and no checkpoint is refused. `--overwrite` and
  `--resume` are gone.

It also records how the signals that stop a run are to fit the same rule.
And it records how `umbra encode` words its refusal of a movie that
exists.

## Why

`umbra render` had five options for its run directory and what a run
writes into it:

- `--overwrite` emptied a directory that held files;
- `--resume` continued the run whose checkpoint was there;
- `--stats` wrote the report;
- `--no-checkpoint` turned the checkpoint off;
- `--checkpoint-interval` set how often the checkpoint was written.

Each was one more thing to learn. The wrong combination either failed or
lost work. A render suspended at night and started again with the same
command was refused until the user found `--resume`. `--overwrite` given
out of habit deleted the frames and the checkpoint of a run that could
have been resumed.

The run directory already follows from the command line. Its checkpoint
already says whether its run has completed. What the run directory holds
is enough to know what the user wants.

## The run directory decides

| The run directory | `umbra render` |
| --- | --- |
| missing or empty | renders from the first frame |
| holds a checkpoint | resumes from it; a checkpoint of a run that changed (ADR 0026) is refused, with an error that names what changed and says to remove the run directory, and the checkpoint is kept |
| holds anything else, and no checkpoint | is refused before anything slow, with an error that names the run directory and says to remove it to render again |

- A run that resumes says so before it renders, at the default log level.
  It names the run directory and the frame it resumes at. It also says how
  many passes of each of that frame's products the checkpoint holds.
- A checkpoint that cannot be read, cut short or written over, is refused
  like one of a run that changed. It is kept.
- umbra does not tell finished frames apart from other files. Frames,
  `stats.<frame>.json` files and a file that is not umbra's are all "files
  and no checkpoint". A run that crashed before its first checkpoint leaves
  frames and no checkpoint too. It is refused like a completed one. The
  error says that the run may have ended before its first checkpoint. It
  also says that removing the directory renders it again.
- umbra never deletes what a user must decide to lose. It deletes neither
  the files of a run directory it refuses nor a checkpoint it cannot use.
  Removing the directory is what `--overwrite` was.
- Every refusal is a usage error, exit status 2. Every refusal ends in the
  same words: "remove '<path>' to render again" (`RemoveToRenderAgain`,
  include/umbra/resume/run_directory.h).

## Every run writes its checkpoint and its stats

The checkpoint is written every 15 minutes while the run renders, and as
it suspends. The interval is fixed. A crash loses at most a quarter of an
hour of the render.

A fixed interval has to suit the largest frame on the slowest disk. An 8K
frame of several render vars makes a checkpoint of hundreds of megabytes.
On a network disk, writing it can take seconds. It must stay well under
the 5% of the interval that ADR 0026 warns about. A user who does not know
of the checkpoint is the one who would lose a night of render. So there is
no way to turn it off.

Every run writes the stats report, one `stats.<frame>.json` per frame
beside its images (ADR 0030). A frame's file is a few kilobytes against
megabytes of images. The figures are most wanted after a run nobody
thought to measure.

## The signals

The signals that stop a run are to change in the same spirit. Then one
keystroke never loses work by accident. This decision records the signals.
They are built separately:

- **Ctrl-C (SIGINT) cancels after a confirmation.** The progress line asks
  for a second Ctrl-C within 5 seconds. Without it, the run goes on.
- **Ctrl-Z (SIGTSTP) suspends**, as SIGTERM does. It says that running the
  command again resumes the run.
- **Only Ctrl-\ (SIGQUIT) ends umbra at once**
  (docs/adr/0033-diagnostic-signals-are-handled-in-process.md). A second
  SIGINT, SIGTERM or SIGTSTP no longer does.

## `umbra encode`

`umbra encode` has no `--overwrite` either. It refuses when a movie it
would write already exists. Its error ends in the words a run directory's
refusal uses: "remove '<movie>' to encode it again"
(`RemoveToEncodeAgain`, beside `RemoveToRenderAgain`).

## Considered options

- **Keep `--resume` and `--overwrite`, but make the error name them.** The
  error already did. A user still had to read it and run the command
  again. `--overwrite` still deleted what could have been resumed.
- **Delete a completed run's files automatically.** umbra keeps no list of
  the files a run wrote (ADR 0030). So umbra cannot tell a completed run's
  frames from a user's files, or from a crashed run's frames. Deleting any
  of them on a guess is the loss this decision is meant to prevent.
- **Resume a run directory with frames and no checkpoint by skipping the
  frames on disk.** A frame on disk is not known to be finished or of this
  scene. A frame half written by a crash would end up in a movie. So would
  a frame written by another version of the scene. A checkpoint carries
  the run's identity. Frames do not.
- **A manifest of the files a run wrote** (`run.json`). It would let umbra
  tell its frames from other files. ADR 0030 rejected it for the same
  cost: one more file and format to keep true at every write.
- **Keep `--checkpoint-interval` for experts.** One option nobody needs to
  know is still one more to document and test. A user weighs a fixed
  interval anyway: it is the time a crash would lose.

## Consequences

- `umbra render` has no option for its run directory beyond `--root`. The
  same command starts a run, and resumes it after a suspend, a failure or a
  crash.
- `--overwrite`, `--resume`, `--stats`, `--no-checkpoint` and
  `--checkpoint-interval` are unknown options, a usage error.
- Rendering a run directory again means removing it first, by hand.
- A run that crashed before its first checkpoint, in its first 15 minutes,
  is refused like a completed one. It starts over once its directory is
  removed.
- Every run writes its checkpoint and its stats files, whether or not
  anyone reads them.
