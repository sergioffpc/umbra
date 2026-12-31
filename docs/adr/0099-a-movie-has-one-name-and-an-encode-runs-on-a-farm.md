# A movie has one name, and an encode runs on a farm

This decision revises four others:

- docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md and
  docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md. A movie's name
  holds no date and time. It is always `<scene>-<product>.mp4`, or
  `<scene>.mp4` for the implicit product, whether its frames are finished or
  not.
- docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md. `umbra
  encode` has `--overwrite`, and its refusal of a movie that exists names the
  option: "'<movie>' exists already; give --overwrite to replace it".
- docs/adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md. For
  `umbra encode`, exit status 75 means stopped. The scheduler runs the command
  again with `--overwrite`, which encodes every movie again.

## Why

A render farm runs `umbra encode` as a job of its own, once the frames are
rendered and denoised. Three things stood in its way:

- **A movie of unfinished frames had the time of the encode in its name**
  (ADR 0090). Each try of one task made another movie, and the farm could not
  tell which file was the task's.
- **A movie that existed was refused, and only a user could remove it**
  (ADR 0039). A task that stopped after its first movie could not go on: the
  next try was refused for the movie that the task itself wrote.
- **The command could not be checked before it was queued, and a stop lost
  the work** with an exit status that did not say what to do next. A
  scheduler limits a job's time through SIGTERM (ADR 0053), and `umbra
  encode` had no rule for it.

## The decision

- **A movie has one name.** `<scene>-<product>.mp4`, with no date and time.
  Unfinished frames make the movie under that name, and a warning counts them.
- **umbra replaces nothing that exists unless `--overwrite` is given.** A
  movie that exists is a usage error, found before anything is encoded. With
  `--overwrite`, the new movie replaces the old one once it is complete, as
  umbra writes its files: until then the old movie stays.
- **`umbra encode --dry-run` makes every check that needs no frame.** It
  opens the stage and its render settings without payloads, and checks the
  products, their frame tokens, the names of their movies, and that no movie
  exists, unless `--overwrite` is given. It reads no run directory and no
  frame, and writes nothing. It prints one line of JSON, as `umbra render
  --dry-run` does: the build, the scene, the settings, their directory and the
  movies. It exits with 0 when the checks pass, and with 2 when one fails.
- **The exit statuses are those of a job:**

  | Exit status | When |
  | --- | --- |
  | 0 | every movie was written |
  | 75 | SIGTERM or SIGINT stopped it |
  | 1 | a failure midway |
  | 2 | a usage error, found before anything is encoded |

- **SIGTERM and SIGINT stop the encode.** The movie in progress stops before
  its next frame and loses its temporary file. The movies that are complete
  stay. A second signal changes nothing but a line, "already stopping; Ctrl-\
  ends at once": as ADR 0039 decides for a render, only Ctrl-\ (SIGQUIT) ends
  umbra at once.
- **A job that goes on encodes every movie again.** The tries after the first
  pass `--overwrite`. The check at submission refused any movie that was there,
  so a movie that exists is the job's own.

## Consequences

- A review movie and the final movie share one name. The final encode needs
  `--overwrite`. Whoever wants to keep a review moves it first.
- `umbra join` and `umbra encode` share how a signal requests a stop
  (`apps/umbra/stop_signals.h`). `umbra join` keeps its rule: a second signal
  ends it at once.
- `penumbra encode` submits an encode job, checked with the dry run, and runs
  it again after a stop, with `--overwrite`
  (docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md).

## Considered options

- **Keep the time in the name, and give the farm the name to use.** Rejected.
  Every reader of the movies, people and the farm, would have to know which of
  several files is the latest, and old reviews would pile up.
- **Skip the movies that exist, and encode the rest.** Rejected. A movie that
  exists may be of other frames, or of another layer. umbra cannot tell, so it
  replaces only on demand.
- **Resume a stopped movie from its last frame.** Rejected. An encode takes two
  passes, and the second starts only once the first has measured every frame.
  A movie is quick to encode beside the render of its frames.
