# Only the render node renders: the coordinator reads the settings without Hydra and has no devices

This decision revises these ADRs:

- docs/adr/0012-umbra-is-a-hydra-renderer.md: in a distributed render, only
  the render node is a Hydra renderer.
- docs/adr/0013-devices-render-from-their-own-memory.md: the coordinator
  has no devices, and a render node's devices commit from its own sync.
- docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md,
  docs/adr/0025-a-run-ends-with-measured-hints.md,
  docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md and
  docs/adr/0032-a-bridge-is-not-a-gateway.md, each as its own opening says.

A distributed render has two roles, the render node and the coordinator.

The **render node** renders:

- It opens the stage itself, from the same file by the same path as every
  other render node.
- It syncs each frame through Hydra and commits it on its own devices.
  Those devices render from their own memory, as ADR 0013 says.
- It renders the sample passes it is handed.
- It sends back a **partial film** of each product frame. A partial film is
  the merge of its devices' films, with the ranges of the passes it holds.

The **coordinator** orchestrates:

- It reads the render settings.
- It hands out the passes of each product frame in blocks, to the render
  nodes that ask.
- It folds the partial films into one film per product frame.
- It denoises and writes the products.

The coordinator holds no scene, builds no render index, runs no sync and
creates no device.

## What each side reads of the stage

The coordinator opens the stage through the USD bridge (`src/ext/usd`). It
reads the chosen RenderSettings prim through OpenUSD's UsdRender schema,
without Hydra (`include/umbra/ext/usd/render_settings.h`). It reads, at
each frame's time code, the products, their framing, render vars and
samples per pixel. The render node reads the same prims through Hydra's
render settings flattening, as a local render does.

Both convert the prims by the same rules, which the render module owns
(`include/umbra/render/render_vars.h`,
`include/umbra/render/buffer_layout.h`). The rules decide these things of
a product:

- the vars umbra renders;
- their channels and channel types;
- the samples per pixel;
- the render buffers.

So a render node's film and the coordinator's agree plane for plane.

Some values only the camera model gives: a product's worldToCamera and
worldToNDC, and its file's pixel aspect ratio under a conform policy. The
coordinator does not compute them. Each render node's sync evaluates its
cameras. Its commit of a frame (`kCommitted`) carries each product's view
of the frame. The coordinator writes that view into the product's file.

## No scene crosses the network

A render node receives the run (the scene's path, the settings, the
frames) and blocks of passes. It sends partial films. No change set, no
snapshot of the stage and no device state crosses the connection
(`include/umbra/remote/protocol.h`). A pass computes the same on whichever
device of whichever render node renders it. So the fold of the partial
films, each weighted by its passes, is the image a local render gives. It
differs only by the rounding of the merge.

## Handing out a frame's products

The coordinator hands out the passes of the oldest product of the frame
that has passes to hand out. Take a product whose passes are all handed
out, but not yet folded. It holds up no request: the next request takes
the next product's passes. So a render node's devices move on while the
product's last films come. They do not idle up to T at each product's end.

A render node that is lost or leaving returns the passes it held. Those
passes may be of a product the others have moved on from. So a device
leaves a product whose feed holds nothing only for one whose feed holds
passes. The device goes back to the product when passes of it come later
(`include/umbra/remote/blocks.h`, `src/delegate/frame_render.h`).

An empty block of a product frame (`kBlock` with no pass) still means that
the product has no pass left. The coordinator sends it once every pass of
the product is folded. It ends that product alone on the render node,
which finishes the product then.

## Considered options

- **The coordinator syncs and ships change sets**, as today's workers
  receive them. Every frame's change set crosses the network. The
  coordinator keeps a copy of the stage for the render nodes that join
  late. A scene too large for one machine's memory cannot render at all.
- **A product's passes handed out only once the products before it are
  folded**, so that a device never needs to go back to a product. Every
  render node then waits up to T at each product's end for the last films.
  That is about 13% of a one-device render's time on a frame of several
  products.
- **The coordinator is a render node too**, rendering on its own devices
  beside the others. It would hold a scene and devices. It would run the
  sync and the commit beside the hand-out and the fold. Instead, on one
  machine, umbra runs a render node of its own beside the coordinator. So a
  local render and a cluster render run the same code.

## Consequences

- The coordinator's module, `coordinator`, links no Hydra library and no
  device backend. `forge lint --only modules` checks it.
- The render delegate gains a way to take a product's passes from a feed
  and hand back its merged film instead of denoising it
  (`include/umbra/device/product_passes.h`). A render node's delegate does
  not denoise or write.
- Every render node must reach the scene's files by the same path, on a
  file system every machine shares.
