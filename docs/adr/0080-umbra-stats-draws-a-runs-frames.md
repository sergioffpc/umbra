# umbra stats draws a run's frames

This decision revises docs/adr/0073-umbra-stats-shows-a-runs-report.md.
For a run of several frames, `umbra stats` showed one line per frame. It
now shows how the frames' times spread, with a sparkline of each, and names
the frames whose time stands out. The frame lines are gone from the text.
`--json` still holds every frame's report. `--against` is renamed
`--compare`.

Revised by docs/adr/0081-umbra-stats-takes-the-scene.md. `umbra stats`
takes the scene, and joins every run of its settings. `--compare` takes the
base's scene, beside `--compare-render-settings` and `--compare-root`. The
totals name the runs not completed.

Revised by docs/adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md. Under the list of slow frames, a
section names the frames to look at: black, with samples dropped, or sat out
by a device.

## Why

A line per frame tells little about a run of many frames. A run of 48
frames printed 48 lines of nearly the same figures. A run of 1000 printed
1000. A person had to read them all to find a slow frame or a trend, such
as a shot that grows heavier in its middle.

What a person asks of a run's frames is how alike they are, and which
frames stand out. The median, a high percentile and the range answer the
first. A sparkline shows a trend or a spike in one line. A list of the
frames far over the median answers the second.

## The decision

Under its totals by phase, a run of several frames shows:

- the spread of the frames' times: their median, their 95th percentile by
  the nearest rank, and their least and most time;
- a sparkline of those times, one column a frame, in the order of the
  frames;
- the same two lines for the frames' render times;
- the frames whose time is over 1.5 times the median, the first eight
  named and the rest counted, or `none`.

```text
  frame time: median 1.08 s, 95th percentile 1.15 s, 836 ms to 1.18 s
    ▃▆▆▆▇▆▆▆▆▆▇██▇▆▇▇▆▆▆▇▇▆▆▆▆▆▆▆▆▆▆▆▇▇▇▇█▇▇▇▆▆▆▅▆█▁
  render time: median 537 ms, 95th percentile 585 ms, 402 ms to 614 ms
    ▁▆▅▅▆▅▅▅▅▆▅▇█▆▆▅▇▆▆▅▅▇▆▅▆▅▅▆▆▆▅▅▅▆▆▆▆▇▆▆▆▆▆▆▆▆▆█
  frames over 1.5× the median: none
```

A sparkline takes at most 64 columns. A run of more frames shares each
column among consecutive frames, and the column draws the most time among
them, so that a spike is never averaged away. The lowest block, ▁, is the
least column, and the highest, █, the most. The sparkline thus magnifies
the differences between frames. The line above it gives the range they
span, so a flat run reads as flat.

A script that needs each frame's time reads it from `--json`, which holds
every frame's report as before.

The comparison with a base run is unchanged, and still goes frame by frame.
Its option is renamed: `--compare=<base run directory>`, which says what it
does, in place of `--against`.

### Amended: one hint for each rule

ADR 0073 shows the hints the frames fired, each once. But a hint's finding
gives its frame's figures, so a rule fires a different hint in every
frame. A run of 48 frames under CPU pressure showed 88 hints of one rule,
from the coordinator node and the render node of each frame.

`umbra stats` now shows one hint for each rule, in the order the rules
first fired. It shows the hint of the slowest frame that fired the rule.
Over several frames, a line under it counts the frames:

```text
hint: umbra's threads waited for a CPU 499 ms of the frame's 1.70 s (29%), while umbra used 9.6 of the 12 CPUs it may run on: other processes took the rest.
      Find the processes that take the CPUs, or render with umbra alone on the machine:
      top -o %CPU
      in 47 of 48 frames, as in frame 2, the slowest
```

The slowest frame stands for the rule since a rule's figures differ from
rule to rule, and no one measure says which hint is the worst. `--json`
keeps every hint.

## Considered options

- **Keep the line per frame, under the spread.** The spread would answer
  the question at the top, and the lines would follow. But the lines are
  the long part that nobody reads, and `--json` already holds them.
- **A bar per frame, split by phase.** It shows each frame's denoise beside
  its render. But it keeps a line per frame, so it grows with the run.
- **A chart of columns, time against frame, from zero.** It is honest
  about scale. But it takes many lines, and a run of frames that differ by
  10% draws as a flat block.
- **Scale the sparkline from zero.** A run of frames that differ by 10%
  then draws as one block repeated. The range printed above it serves the
  honesty that zero would.

## Consequences

- A run of any length shows in the same number of lines.
- A slow frame and a trend show at a glance, and the frames that stand
  out are named.
- The text holds characters beyond ASCII. A terminal or a log that shows
  UTF-8 shows them. `umbra stats --compare` already writes `−`.
- A person who wants every frame's time uses `--json`, with `jq`.
- A script that passes `--against` fails with a usage error, and passes
  `--compare` instead.
