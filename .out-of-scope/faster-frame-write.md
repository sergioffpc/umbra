# A faster frame write at the cost of the denoise

umbra does not make a frame's write faster by denoising at a lower quality.
It keeps no second product film either. The write's denoise keeps its three
filters, all at OIDN's high quality, on the coordinator node's CPU.

## Why this is out of scope

The coordinator node writes each frame on a thread of its own. It denoises
each product, then writes the EXR. The next frame renders meanwhile. Only
the next frame's last partial film waits, because the write frees the
product film only once it has written the product. So a frame lasts about
the longer of its render and the previous frame's write.

At 3840×2160 on a 32-core host, the write takes about 6.9 s:

| Step | Time |
|---|---|
| The albedo prefilter | 1.9 s |
| The normal prefilter | 1.9 s |
| The color filter, HDR, high quality, clean aux | 1.95 s |
| The EXR write, ZIP | 0.85 s |
| The color conversion and the transfers | 0.2 s |

The write sets the pace only when a frame renders in less time than that,
as in a preview of few samples per pixel. A production frame renders for
longer, and its write hides behind the next frame's render.

The ways to a faster write each cost something umbra does not trade:

- **Prefilters at a lower quality, or none.** The color filter trusts its
  albedo and normal fully (cleanAux). A weaker prefilter blurs a fine
  texture or edge, which the color filter then blurs too. Or it leaves
  noise, which the color filter keeps as detail. Without the prefilters,
  the color filter trusts noisy guides less, and leaves noise or smooths
  near edges. The loss is largest at few samples, with depth of field or
  motion blur.
- **A second product film per product.** The writes run one at a time,
  and each denoise already uses every thread of the host. With two films,
  frame N+1 finishes at once, and frame N+2 waits for N+1's write. The
  pace stays one frame per write. Each 4K product costs about 800 MB more
  on the coordinator node, for about 0.3 s per frame.
- **The denoise on a GPU of the coordinator node's host.** The coordinator
  node has no devices
  (docs/adr/0035-only-the-render-node-renders.md). On a single machine,
  the GPU is the render node's, and a denoise there competes with the next
  frame's render.

The write's time grows with the pixels, not with the samples. A run of 4K
previews that must go faster can lower the resolution, which shortens
both the render and the write.

## Prior requests

- #1130: "Let the next frame fold while the previous frame writes", then
  "A 4K frame's write takes about 6 s, and paces runs of short frames"
