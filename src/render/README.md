# render

What a render does with a frame once its sample passes are rendered, and
what it measures and says of it, with no OpenUSD and no Hydra: the denoise
of a product's color, the files of the render products, the figures of a
frame, the info lines that sum it up, and the hints those figures fire. The
render delegate uses it today, and the coordinator of a distributed render,
which holds no scene, will own these steps. It denoises through the OIDN
bridge, `umbra::ext::oidn`, and depends on `core`, `device`, whose figures
of a commit and of a worker the frame's figures hold, and that bridge.

Public headers (`include/umbra/render/`):

- `denoiser.h`: the denoise through Open Image Denoise: the GPUs a render
  may denoise on and the one it chooses, its three filters, its buffers and
  its progress.
- `outputs.h`: the files of the render products: their names, with the
  frame expanded and resolved against the render's directory, and the check
  that umbra can write them before the render starts.
- `frame_statistics.h`: the figures of a render: each phase's time and
  sizes, per frame and per render product, and the host's peak RSS, which
  the session keeps as each phase ends.
- `frame_summary.h`: the info lines that sum up a frame and a render of
  several frames, and the host's peak RSS.
- `hints.h`: the hints a frame's figures fire, with the state of the
  system, when they show that the render waited on something outside umbra:
  each rule, its thresholds, and the remedy it gives. Its tests are in
  `tests/render/`.
