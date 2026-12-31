# umbra denoise denoises the frames on disk

The maintainer decided this on 2026-12-30, in the triage of #1542. It is built
in parts. #1542 builds the command on the CPU. #1566, #1567, #1568, #1569,
#1570, #1571 and #1572 build the rest, and each says so here when it lands.

## Why

umbra took the noise out of each frame in the run that rendered it, once its
image was whole, for a product with a `denoised` var. That is the wrong place:

- The denoise is tied to the render. To denoise again, with another denoiser or
  other settings, the frame has to render again.
- A steady animation needs the frames around each frame, and a run does not
  always have them. A penumbra task holds one frame by default, and its
  neighbors render on other hosts.

RenderMan's denoiser is a tool that runs on frames already on disk, for the
same reasons.

## The decision

- **A run never denoises**, neither an animation nor one image. The `denoised`
  var leaves umbra (#1568), and a run denoises nothing.
- **A command, `umbra denoise`, denoises frames that are on disk**, of
  animations and of single images:

  ```text
  umbra render --frames=1..240     frames with their noise, on any number of hosts
          ↓
  umbra denoise                    adds the umbraDenoise layer to each frame's file
          ↓
  umbra encode                     the movie
  ```

- **It finds the frames as `umbra encode` does**, with `--render-settings` and
  `--root`, and the same code: every frame of every product in every run
  directory of the settings, the products without a frame token and the run of
  the default time included.
- **The result is a layer named `umbraDenoise`, in the frame's own file.** The
  other layers and the attributes keep their values. The file is replaced
  through a temporary file, as umbra writes its files. The attribute
  `umbra:denoiseDevice` names the kind of device that denoised the frame.
- **A file that changed is left alone.** Before it replaces a frame's file, the
  command checks that the file is still the one that it read. If it changed, as
  when a resumed render wrote the frame again, the command drops its result and
  counts the frame as changed. The check is not atomic. A file that is gone
  when its denoise starts counts as not found.
- **`--frames=<range>`** limits the frames, with the syntax of `umbra render`.
  Frames that are not on disk are counted, and no error.
  **`--exclude-product=<productName>`** leaves a product out, and may be given
  more than once. The implicit product, which has no productName, is left out
  by the name of its files, `<scene>.$FF.exr`. **`--overwrite`** denoises
  again the frames that already have the layer. By default they are skipped and
  counted. A layer named `denoised`, which a run of an earlier build writes,
  does not count as done.
- **A frame that is not finished is denoised too**, and counted apart: its run
  directory holds its checkpoint, after `--to-pass` or a suspend.
- **What it refuses, before it writes anything**, with exit status 2: a product
  that has a color var and no var of the albedo or of the normal, before it
  reads a frame; a product that has a color var and lacks the color, the albedo
  or the normal in any of its frames within `--frames`, which it learns from the header of each of
  those frames' files, and a frame outside `--frames` is not read; a name of
  `--exclude-product` that names no product; a frame that two run directories
  hold.
- **What it leaves out without an error**: a product without a color var. The
  summary names it.
- **What it shows**: a progress while it runs, and one summary line at the end,
  with the frames denoised, those skipped because they have the layer, those not
  finished, those that changed, those not found, the products left out, and the
  time. A failure midway ends the command with exit status 1, and the frames
  already denoised stay denoised.
- **The command's logic is a module of its own, `denoise`**, beside `movie`,
  standing on `coordinator`. `apps/umbra` holds the glue alone.
- **Each frame is denoised alone**, so an animation still flickers. Denoising
  across neighboring frames is #1556.

What the later issues decide:

- **Devices (#1566).** `umbra denoise` takes `--devices`, with the syntax and
  the code of `umbra render`, and the CPU by default. With GPUs, one denoiser
  runs per GPU, and each takes the next frame from one shared list. The command
  never changes kind on its own, and `none,<kind>` is a usage error. It refuses
  to denoise the frames of a product with one kind while other frames of it hold
  the attribute of the other kind, since the CPU and the GPU need not give the
  same result. #1566 built this. Named CPU nodes, as `cpu0`, keep every thread
  of the command on their cores, through the threads' affinity, since Open
  Image Denoise makes its own arena of oneTBB, which umbra cannot bind to a
  node.
- **Figures (#1567).** The command writes `stats.denoise.json` in the settings'
  directory: one entry for each product and frame that it denoised, with the
  time, the device and whether the frame was not finished, at schema version 1.
  It joins with the file that is there, drops the entries of frames that it
  visits without the layer, and reads the file again when it changed before the
  replace. There is no lock file. `umbra stats` shows a denoise section, and a
  `denoise` member in `--json`. This part is built.
- **The run stops denoising (#1568).** `denoised` leaves the table of render
  vars. A render var whose name starts with `umbra` and an uppercase letter is
  refused, since umbra keeps such names for the layers that it adds. A run warns
  of a product that has the color and lacks the albedo or the normal. The
  denoiser moves into the module `denoise`.
- **`umbra encode` chooses the layer for a whole product (#1569, built).**
  Before it encodes anything, it reads the header of every frame of a product.
  It shows `umbraDenoise` when every frame has it, and the color with one
  warning, that the movie has its noise, when none has. It refuses a product
  that has it in some frames only, with exit status 2: the error lists the
  frames without it, and says to run `umbra denoise` or to give
  `--layer=color`. `--layer`, when given, decides alone, and the frames are not
  read for the choice. A layer named `denoised` is not `umbraDenoise`, and no
  movie shows it unless `--layer` names it.
- **`stats.encode.json` (#1570)**, and its section in `umbra stats`.
- **penumbra (#1571), built.** A denoise is a job of its own, which
  `penumbra denoise` submits, and which may follow the render job with
  `--after`
  (docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md).
- **A farm (#1572), built.** `umbra denoise` gains `--dry-run`, and the exit
  statuses of a job:

  | Exit status | When |
  | --- | --- |
  | 0 | every frame was handled |
  | 75 | SIGTERM or SIGINT stopped it |
  | 1 | a failure midway, or a file of figures that cannot be written |
  | 2 | a usage error, found before anything is written |

  The dry run makes every check that needs no frame: it opens the stage and its
  render settings without payloads, and checks the products and their vars, as
  the command does before it reads the frames. It reads no run directory and no
  frame, writes nothing, and prints one line of JSON, as `umbra render
  --dry-run` does: the build, the scene, the settings and their directory. It
  exits with 0 when the checks pass, and with 2 and the message of the command
  when one fails.

  On SIGTERM or SIGINT, the command finishes the frames that it is denoising,
  writes them, starts no other, writes the figures of the frames it denoised,
  and exits with 75. A warning after its summary
  says how many frames it left. Going on is running the command again, which
  skips the frames that have the layer. There is no checkpoint. A second signal
  changes nothing but a line, as for `umbra encode`
  (docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md): only
  Ctrl-\ (SIGQUIT) ends umbra at once, and a frame's file is replaced only
  once its result is whole, so every file stays whole.

  On a farm, a denoise task that exits with 75 goes back into the queue, unless
  someone stopped it
  (docs/adr/0104-a-denoise-is-a-job-that-follows-the-job-it-needs.md).

## Consequences

- A frame can be denoised again, and with another denoiser, without rendering
  it again.
- A render farm denoises in a job of its own, after the frames of a shot are
  rendered.
- Writing into a frame's file reads and writes all of it again, a cost of the
  order of the denoise itself for a large frame. Keeping the denoised color in
  the frame's file keeps one file per frame, which every tool already reads.
- The layer names that start with `umbra` and an uppercase letter belong to
  umbra.
