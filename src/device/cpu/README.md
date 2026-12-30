# cpu

The CPU device, `umbra::device::cpu`, renders with the cores of one NUMA node.
A NUMA node is a group of cores with memory of its own beside it, which they
read faster than the memory of another node
(`include/umbra/base/machine/cpu_topology.h`). Each NUMA node of the machine
has one CPU device. It implements the `Device` interface of
`umbra::device::pipeline`, which never depends on it.

## From a scene to an image

1. **Commit.** The device receives the prims that changed: meshes, lights,
   cameras, materials and textures. It copies them into its node's memory
   (`copies.h`). Over each mesh it builds a tree of boxes, with which it finds
   quickly what a ray meets (`bvh.h`).
2. **Zone.** The device cuts the image into small squares, the image tiles,
   numbered along the path that the stage chooses. It takes zones: a zone is a
   run of consecutive image tiles, with every sample pass left of them. A
   sample pass is one sample of every pixel. Each of its threads takes an image
   tile and renders all its passes, in steps of 16, then takes the next one
   (`zone_render.h`). The device sizes its zones by its speed. At the end of a
   product, a thread with nothing left to take helps another: the image tile
   splits into parts of 8 × 8 pixels, a thread each
   (`split_image_tiles.cc`).
3. **Image tile.** A thread follows about a thousand paths of light at once. It
   takes all of them through one step before the next: start at the camera, find
   what each ray meets, shade it, test the shadow rays (`paths.h`, `stages.h`).
4. **Ray.** To find what a ray meets, the device calls Embree, Intel's ray
   tracing library for CPUs (`trace.h`).
5. **Film.** The mean of each pixel's samples goes into the device film. At
   the end, the device hands its film to the host, which joins the films of
   all the devices.

Between the commit and the first product of a frame, the device may take the
frame's guiding field (`CpuDevice::Guide`). It copies the field into its node's
memory, and each bounce then draws from the material and the field together
(`include/umbra/render/backend/integrator/guided_bsdf.h`). The next commit
drops the field. Without one, the device renders exactly as it does unguided.

All of this runs on threads that keep to the node's cores, and reads only the
node's memory (`arena.h`, `docs/adr/0004-render-devices.md`,
`docs/adr/0013-devices-render-from-their-own-memory.md`).

## The module

The CPU device calls Embree's API directly. It uses the handles, errors and
conversions of the Embree bridge, `umbra::base::bridge::embree`. On its hot
path it calls only the functions that the bridge declares again as nonblocking
(`docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md`).

Public headers (`include/umbra/device/cpu/`):

- `cpu_device.h`: `CpuDevice`, the device of a NUMA node. It also defines the
  rays that the device traces, and what a ray meets.

Sources (`src/device/cpu/`):

- `cpu_device.cc`: the device. It runs its commits and its renders on its
  arena. When Embree runs out of memory in a commit
  (`RTC_ERROR_OUT_OF_MEMORY`, `kResourceExhausted`), the device counts what it
  holds, by kind, and then drops it all. So its last commit's figures say what
  filled its memory. After each commit, it counts the bytes it holds by kind:
  its copies, its film, its paths, and Embree's bytes as its structures. It copies the
  frame's guiding field on its arena too, and counts it under its own kind,
  `kGuiding`. A learning phase's bounce records, each thread's list of the
  places of light samples that it fills, and the array that the light samples
  are traced into, count with the paths.
- `arena.h`: the device's threads. They work in a oneTBB arena bound to the
  node, and bind their memory to the node as they enter it.
- `embree_memory.h`: the bytes that Embree holds for the device. Embree's
  memory monitor charges them to the device whose arena allocates them. The
  tests have the monitor refuse Embree's allocations, to run a device out of
  memory.
- `held.h`: what the device holds from one commit to the next, by id: its
  copies, its BVHs, its TLAS and the table of the lights that it samples.
- `commit.h`: the device's commit. It applies the ids of the change set, makes
  the copies, brings the BVHs up to date, and builds the TLAS anew. It counts
  its figures as it goes. `commit_log.h` logs, at trace level, what the commit
  did to each prim.
- `copies.h`: the device's own copies of the prims. Each group of members that
  an update replaces together lives in memory of its own, which is freed at
  once. A storage that measures lays the bytes out as one that holds, and
  holds none.
- `estimate.h`: the device's estimate of a frame's memory, without a commit
  (`include/umbra/device/pipeline/memory_estimate.h`). It measures each copy
  as a commit would make it, so the copies, the film and the paths are known
  to the byte. Embree's BVHs and TLAS, and the lists that a commit grows, are
  ranges; the file shows how their bounds follow.
- `bvh.h`: the device's BVHs, one per prototype and one per light with a
  shape, and the TLAS over their instances. Each placement says which
  prototype or light an instance is, and how far rounding may put a point off
  its surface. `bvh.cc` owns watertight tracing. It also converts Embree's ray
  into the ray of a light's shape (`ShapeRayOf`), and the shape's hit into
  Embree's (`HitOf`).
- `trace.h`: the trace of a ray, on the hot path. It owns ray tracing with
  Embree. It finds what a ray meets first, what each ray of a packet meets
  first, whether anything blocks a shadow ray, and the base color of a hit.
- `paths.h`: the paths that a thread has under way, and the rays that they
  wait for. It owns the wavefront stages, the structure of arrays, and the
  size of a thread's buffer.
- `stages.h`: the render of one image tile through the wavefront stages, on the
  hot path.
- `learning.h`: what a learning render keeps. Each thread keeps the records of
  its paths' bounces, and puts their light samples in places of the render's
  output that no other thread writes.
- `render.h`: the device's render state, and the render of the learning
  phase. The render state is everything that a render reads, made on the
  arena: the copies and BVHs, the film, the sampler's cache, the spectral
  tables, the frame's guiding field, the threads' buffers of paths, and the
  inputs of the product. As a product starts, it cuts the data window into
  image tiles of `kImageTileSize` pixels a side, and numbers them in the
  product's image tile order (`include/umbra/contract/product/image_tiles.h`).
- `zone_render.h`: the render of a product's zones. The device's own thread
  takes the zones from the counter, and starts a worker, a task of the arena,
  for each image tile of them. A worker renders its image tile through the
  passes of its zone in steps of `kStepPasses`
  (`include/umbra/contract/pass/pass_feed.h`), then takes the next image
  tile. No thread of the arena waits for a zone. Between two steps, a worker
  pauses while the film goes to the host, when a `CopyRequest` asks, or gives
  its image tile back when the run stops. The film also goes at the end, and
  on a render node before the device waits for a zone. The device takes
  zones as large as `contract::pass::ZoneSize` says: its share by rate of the
  work at hand, by the time its steps measure. An image tile whose thread
  finds another idle, with nothing
  left to take, splits into parts that the threads render a step at a time
  (`split_image_tiles.cc`, `zone_work.h`). The code within an image tile is
  `[[clang::nonblocking]]`.
