# denoise

How `umbra denoise` takes the noise out of the frames that a scene's runs have
rendered, each into its own file. A render leaves some noise in every frame:
the grain of a pixel whose samples are too few. A denoise replaces each pixel by
a blend of similar pixels near it
(`include/umbra/denoise/denoiser.h`). It needs no new samples, so it
is a step of its own, after the render, and can be done again with other
settings without rendering anything again
([ADR 0100](../../docs/adr/0100-umbra-denoise-denoises-the-frames-on-disk.md)).

```text
umbra render     frames with their noise, in the run directories
      ↓
umbra denoise    adds the umbraDenoise layer to each frame's file
      ↓
umbra encode     the movie
```

## From frames to denoised frames

1. **Plan.** The module finds the frames of every product in every run
   directory of the settings, as `umbra encode` finds them
   (`include/umbra/coordinator/directory/product_frames.h`), and reads the
   header of each within `--frames`. Before it writes anything, it refuses a
   product whose frames within `--frames` lack the color, the albedo or the
   normal, which the denoise reads, and a frame that two run directories hold.
   It leaves out a product without a color var, and one that
   `--exclude-product` names. It skips a frame that already has the layer
   `umbraDenoise`, unless `--overwrite`. It refuses a product whose frames
   would hold the layer of both kinds of device, the CPU and the GPU, which
   need not give the same result.
2. **Denoise.** For each frame, it reads the color, the albedo and the normal
   from the frame's file, and denoises them with the module's denoiser, over
   Open Image Denoise: one on the CPU, or one on each GPU, each taking the next
   frame. Each frame is a phase of the progress, `Denoising <file> (3 of 24)`.
   A frame whose file is gone by then counts as not found. Once a stop is
   requested, each denoiser finishes its frame and takes no other, and the
   frames that none took are counted as left.
3. **Write.** It adds the denoised color to the same file, as the layer
   `umbraDenoise`, with the attribute `umbra:denoiseDevice`, which is `cpu` or
   `gpu`. Every other layer and attribute keeps its value. The new file
   replaces the old one through a temporary file, and only when the old one is
   still the file that the module read.
4. **Record.** When every frame is done, or a stop request leaves the rest, it
   joins the figures of each frame denoised into `stats.denoise.json`, in the
   settings' directory: the time, the device and whether the frame was not
   finished. It keeps the entries of the frames
   that it did not take, and drops those of the frames that ended without the
   layer.

## The module

It depends on these modules:

- `core`, `diagnostic`, `identity`, `machine`, `math`, `quantity` and `thread`
  of `base`;
- `umbra::base::bridge::json`, the bridge to nlohmann/json, which writes and
  reads the file of figures;
- `umbra::base::bridge::oiio`, the bridge to OpenImageIO, which reads the
  frames and adds the layer;
- `umbra::base::bridge::oidn`, the bridge to Open Image Denoise, which
  denoises them;
- `metric` and `product` of `contract`: the kinds of device and their names,
  the JSON of a time code, and the render products;
- `directory` of `coordinator`, which finds the frames.

Public headers (`include/umbra/denoise/`):

- `denoiser.h`: `Denoiser`, which runs Open Image Denoise over one frame. This
  file owns what denoising is, and how the albedo and the normal help it. A
  `Denoiser` can run on the CPU or on a GPU.
- `denoise_plan.h`: `PlanDenoise`, which chooses the frames and refuses what
  it cannot denoise. This file owns the layer `umbraDenoise` (`kDenoiseLayer`),
  which frames count as not finished, and the name by which `--exclude-product`
  leaves out the implicit product (`ImplicitProductName`).
- `denoise.h`: `DenoiseFrames`, which denoises the frames of a plan into their
  files. This file owns what a denoise keeps of a frame's file, how it finds
  that the file changed, and the attribute `umbra:denoiseDevice`
  (`kDenoiseDeviceAttribute`).
- `denoise_stats.h`: `UpdateDenoiseStats` and `ReadDenoiseStats`, which join
  and read `stats.denoise.json`. This file owns what the file holds, and how two
  commands at once share it without a lock.

`umbra denoise` (`apps/umbra/commands/denoise.h`) reads the scene's render
settings, finds the run directories and the devices of `--devices`, makes the
denoisers and calls the module.

The tests are in `tests/denoise/`.
