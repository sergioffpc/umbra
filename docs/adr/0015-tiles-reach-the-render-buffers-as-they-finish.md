# Image tiles reach the render buffers as they finish

Superseded by docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md.

This decision revises the section "Films and the merge" of
docs/adr/0014-frames-render-in-tiles-from-one-counter.md. A device no longer
copies its image tiles into the render buffers once the counter is exhausted. It
copies each image tile as soon as it has rendered it. A display can then show
the product while it renders.

## Each image tile is copied, then finished

Each device still renders into a film of its own, in its own memory. When it has
rendered an image tile, the device copies that image tile's pixels from its film
into the render buffers, in host memory. The thread that rendered the image tile
makes the copy:

- a CPU device copies from a worker of its arena;
- a GPU copies the image tiles of each launch through a device-to-host copy.

Then the device marks the image tile finished, in a flag of the image tile
queue, with a release store. It counts the image tile into the progress. The
image tiles of two devices never overlap, so the copies take no lock. Neither
the copy nor the flag allocates.

An image tile's pixels in the render buffers are final once its flag is set. A
thread that reads the flag with an acquire load may read those pixels while the
other image tiles render. The product is rendered when every device has
returned.

## The display

A display, when the render has one, shows the product from a host thread of its
own. The render pass starts that thread as the product starts. It stops the
thread once every device has returned. Every few tens of milliseconds, the
thread looks for the image tiles finished since it last looked. It hands their
windows to the display, which reads their pixels from the render buffers.
Nothing the devices run waits for the display. A slow or lost display delays
only its own thread.

## Considered options

- **Copying at the end of the product**, as before, and a display that
  shows only rendered products. A product could not be watched while it
  renders.
- **A queue of finished image tiles**, which the devices push to and the display
  pops from. A flag per image tile is simpler, and takes no capacity to size.
  The display needs no order.
- **The display reading the devices' films.** A GPU's film is in its own
  memory. The next product reuses a CPU device's film while the display may
  still read it.

## Consequences

- Devices write host memory while the other devices render:
  - a CPU device across sockets, when the render buffers are on another
    node;
  - a GPU across the PCIe bus, once per launch rather than once per
    product.
- The image tile queue holds one byte per image tile, allocated as the product
  starts, outside the hot path.
- A render without a display pays only the flag of each image tile.
