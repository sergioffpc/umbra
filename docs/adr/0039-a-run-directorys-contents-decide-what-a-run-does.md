# A run directory's contents decide what a run does

This decision revises:
- docs/adr/0023-phases-are-timed-and-reported.md: every run writes its
  stats report, one `stats.<frame>.json` per frame, and `--stats` is gone;
- docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md: every run writes its
  checkpoint every 15 minutes, `--no-checkpoint` and
  `--checkpoint-interval` are gone, and a run resumes whenever its run
  directory holds a checkpoint, without `--resume`;
- docs/adr/0030-a-run-writes-into-its-own-directory.md: a run directory
  that holds files and no checkpoint is refused, and `--overwrite` and
  `--resume` are gone.

It also records how the signals that stop a run are to fit the same rule,
and how `umbra encode`'s refusal of a movie that exists words it.

## Why

`umbra render` had five options for its run directory and what a run
writes into it: `--overwrite` emptied a directory that held files,
`--resume` continued the run whose checkpoint was there, `--stats` wrote
the report, `--no-checkpoint` turned the checkpoint off and
`--checkpoint-interval` set how often it was written. Each was one more
thing to learn, and the wrong combination either failed or lost work: a
render suspended at night and started again with the same command was
refused until the user found `--resume`, and `--overwrite` given out of
habit deleted the frames and the checkpoint of a run that could have been
resumed. The run directory already follows from the command line and
already says, by its checkpoint, whether its run has completed. What it
holds is enough to know what the user wants.

## The run directory decides

| The run directory | `umbra render` |
| --- | --- |
| missing or empty | renders from the first frame |
| holds a checkpoint | resumes from it; a checkpoint of a run that changed (ADR 0026) is refused, with an error that names what changed and says to remove the run directory, and the checkpoint is kept |
| holds anything else, and no checkpoint | is refused before anything slow, with an error that names the run directory and says to remove it to render again |

- A run that resumes says so before it renders, at the default log level:
  the run directory, the frame it resumes at, and how many passes of each
  of that frame's products the checkpoint holds.
- A checkpoint that cannot be read, cut short or written over, is refused
  like one of a run that changed, and kept.
- umbra does not tell finished frames apart from other files. Frames,
  `stats.<frame>.json` files and a file that is not umbra's are all "files
  and no checkpoint". A run that crashed before its first checkpoint leaves
  frames and no checkpoint too, and is refused like a completed one; the
  error says that it may have ended before its first checkpoint, and that
  removing the directory renders it again.
- umbra never deletes what a user must decide to lose: neither the files
  of a run directory it refuses nor a checkpoint it cannot use. Removing
  the directory is what `--overwrite` was.
- Every refusal is a usage error, exit status 2, and ends in the same
  words: "remove '<path>' to render again" (`RemoveToRenderAgain`,
  include/umbra/resume/run_directory.h).

## Every run writes its checkpoint and its stats

The checkpoint is written every 15 minutes, a fixed interval, while the
run renders, and as it suspends. A crash loses at most a quarter of an hour
of the render. A fixed interval has to suit the largest frame on the
slowest disk: an 8K frame of several render vars makes a checkpoint of
hundreds of megabytes, which on a network disk can take seconds, and must
stay well under the 5% of the interval that ADR 0026 warns about. A user who does not know of the checkpoint is the one
who would lose a night of render, so there is no way to turn it off.

The stats report, one `stats.<frame>.json` per frame beside its images
(ADR 0030), is written by every run. A frame's file is a few kilobytes
against megabytes of images, and the figures are most wanted after a run
nobody thought to measure.

## The signals

The signals that stop a run are to change in the same spirit, so that one
keystroke never loses work by accident. This decision records them; they
are built separately:

- **Ctrl-C (SIGINT) cancels after a confirmation**: the progress line asks
  for a second Ctrl-C within 5 seconds, and without it the run goes on.
- **Ctrl-Z (SIGTSTP) suspends**, as SIGTERM does, and says that running
  the command again resumes the run.
- **Only Ctrl-\ (SIGQUIT) ends umbra at once**
  (docs/adr/0033-diagnostic-signals-are-handled-in-process.md); a second
  SIGINT, SIGTERM or SIGTSTP no longer does.

## `umbra encode`

`umbra encode` has no `--overwrite` either, and refuses when a movie it
would write already exists. Its error ends in the words a run directory's
refusal uses: "remove '<movie>' to encode it again"
(`RemoveToEncodeAgain`, beside `RemoveToRenderAgain`).

## Considered options

- **Keep `--resume` and `--overwrite`, but make the error name them.** The
  error already did; a user still had to read it and run the command
  again, and `--overwrite` still deleted what could have been resumed.
- **Delete a completed run's files automatically.** umbra keeps no list of
  the files a run wrote (ADR 0030), so it cannot tell a completed run's
  frames from a user's files or from a crashed run's frames; deleting any
  of them on a guess is the loss this decision is meant to prevent.
- **Resume a run directory with frames and no checkpoint by skipping the
  frames on disk.** A frame on disk is not known to be finished or of this
  scene: a frame half written by a crash, or written by another version of
  the scene, would end up in a movie. A checkpoint carries the run's
  identity; frames do not.
- **A manifest of the files a run wrote** (`run.json`). It would let umbra
  tell its frames from other files, and was rejected in ADR 0030 for the
  same cost: one more file and format to keep true at every write.
- **Keep `--checkpoint-interval` for experts.** One option nobody needs to
  know is still one more to document and test; a fixed interval is what a
  user weighs anyway, the time a crash would lose.

## Consequences

- `umbra render` has no option for its run directory beyond `--root`. The
  same command starts a run, and resumes it after a suspend, a failure or a
  crash.
- `--overwrite`, `--resume`, `--stats`, `--no-checkpoint` and
  `--checkpoint-interval` are unknown options, a usage error.
- Rendering a run directory again means removing it first, by hand.
- A run that crashed before its first checkpoint, in its first 15 minutes,
  is refused like a completed one, and starts over once its directory is
  removed.
- Every run writes its checkpoint and its stats files, whether or not
  anyone reads them.
