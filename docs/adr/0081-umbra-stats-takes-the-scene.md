# umbra stats takes the scene, as umbra encode does

This decision revises docs/adr/0073-umbra-stats-shows-a-runs-report.md and
docs/adr/0080-umbra-stats-draws-a-runs-frames.md. `umbra stats` took a run
directory or one stats file. It now takes the scene, with
`--render-settings` and `--root`, as `umbra render` and `umbra encode` do.
It joins every run of the settings' directory.

## Why

`umbra render` and `umbra encode` take the scene, and find
`<root>/<scene>/<settings>/` themselves. `umbra stats` alone took a path
into that tree. A person had to know the run directory's name, `1-24` or
`1-24x2`, and type it.

A shot rendered by a render farm is split into tasks, each with its own run
directory: `1-24/`, `25-48/`. `umbra encode` joins their frames into one
movie (docs/adr/0030-a-run-writes-into-its-own-directory.md). `umbra stats`
showed one task at a time. The questions a person asks of a shot, how its
frames' times spread and which frames stand out, span every task.

## The decision

`umbra stats <scene> [--render-settings=<name>] [--root=<dir>]` finds the
settings' directory as `umbra encode` does. `--root` defaults to `output`,
and the settings to the stage's. Without `--render-settings`, the command
reads the stage's render settings from the scene's layers, without their
payloads. It takes no run directory and no stats file. A directory or a
`.json` given as the scene fails as a scene that cannot be read.

The command joins the stats files of every run directory there: each run of
frames, and the run of the default time, whose frame is `default`.
`--frame`, `--node` and `--json` keep their meaning, over the joined
frames. One frame joined shows its detail, and several show their totals.

- A frame that two run directories hold is a usage error. The message is
  `umbra encode`'s: it lists the frames and the directories of each, and
  says to delete the run directory that does not belong. `umbra stats`
  never picks one.
- A run that holds a checkpoint is suspended, failed or still rendering. A
  run that lacks the stats file of a frame has not completed either (#1335).
  Each joins with the frames whose stats files exist. One line of the totals
  names each such run and how many of its frames have a stats file:

  ```text
    runs not completed: 25-48 (12 of 24 frames)
  ```

- No run directory at all is a usage error. It names the settings'
  directory, and the `umbra render` command of the same scene, settings and
  root, as `umbra encode` does.

The base of a comparison is given the same way, by three options. Each
defaults to the runs' own value, and any one of them asks for a comparison:

- `--compare=<scene>`: the base's scene;
- `--compare-render-settings=<name>`: the base's render settings;
- `--compare-root=<dir>`: the base's root.

```sh
umbra stats shot010.usda --compare-root=before/output
umbra stats shot010.usda --render-settings=final --compare-render-settings=preview
umbra stats shot010_v2.usda --compare=shot010.usda
```

The base joins its runs by the same rules. Frames match by time code, as
before. A base of another scene or other render settings is named with a
warning, and the comparison goes on, as ADR 0073 decides. A base that is
the runs themselves, of the same scene, settings and root, is a usage
error. The base's settings default to the name the runs' settings resolve
to, so the base's stage is not read.

`umbra render` ends with the command for its scene, whatever the number of
frames, with the `--render-settings` and `--root` it was given:

```text
Stats: umbra stats shot010.usda --render-settings=final --root=/mnt/renders
```

## Considered options

- **Take a settings' directory as well as a run directory.** It would join
  the tasks of a shot. But the person would still type a path that umbra
  builds, and the commands would still differ in what they take.
- **Keep the path, and add the scene as a second form.** Two forms of one
  command differ in what they join, and the help must explain both. The
  scene names everything the path did.
- **Pick one of two files of the same frame.** The newer file may come from
  a run that should have been deleted. `umbra encode` refuses the same
  case, so both commands give the same answer.
- **Leave out the runs that have not completed.** A shot whose last task
  is still rendering would show nothing of that task. A person watching a
  render farm wants the frames so far, and to see that they are not all.

## Consequences

- `umbra render`, `umbra encode` and `umbra stats` take the same arguments
  to name a shot's runs.
- The tasks of a render farm show as one run, with the spread of every
  frame's time.
- `umbra stats` reads the scene's layers when `--render-settings` is not
  given. It needs the scene on the machine where it runs, and OpenUSD. A
  copy of the run directories alone is shown with `--render-settings`.
- A script that passes a run directory or a stats file fails. It passes the
  scene, or reads the stats files with `jq`.
