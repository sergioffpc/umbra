# memory

The `memory` module keeps what a device was given of the scene. Each device
holds a copy of every prim in its own memory. A prim is one thing of the scene,
such as a mesh, a light or a camera. A number, its id, names it. At each commit,
a device receives a change set: the prims added, updated and removed. The module
says how a change set applies to what the device holds, so that every device
does it in the same way, and fails with the same message.

The module also holds two things that a device works out from its prims:

- what to do with a mesh's acceleration structure when the mesh changes. This
  structure is a tree of boxes around the triangles, through which a ray finds
  what it meets without testing every triangle;
- the camera model of a render product, which says how rays leave the camera.

The CPU and GPU devices share the module. `cpu` links it. The GPU module is a
library of its own, and links no other module of umbra. It includes the headers,
and compiles `held_prims.cc` and `accel_update.cc` for itself. `validation`
keeps its records of the prims in the module's tables. The module depends on
these modules:

- `prim`, for the ids, the change sets and the cameras;
- `product`, for the frame parameters that name a product's camera;
- `camera`, of the render backend, which makes the camera model;
- `quantity`, for the counts of refits and motion samples that decide a
  prototype's update;
- `core`.

Public headers (`include/umbra/device/memory/`):

- `id_table.h`: header-only, for the GPU module too. It explains how the ids of
  a change set apply.
  - `IdTable` holds the prims of one kind by id. The value of a prim stays at
    one address until its id is removed.
  - `ApplyIds` applies the ids of a change set to an `IdTable`, in three steps:
    1. It drops the ids removed.
    2. It checks that the table holds each id updated, and that none comes
       twice.
    3. It holds each id added, which must be free, with a new value for the
       device to fill.

    Every id must be below the count of its kind, an `IdCount`.
  - `ApplyIds` fails with an `IdError`: the rule broken, an `IdFault`, and the
    id.
- `held_prims.h`: what the CPU and GPU devices share when they use their tables.
  - `MessageOf` puts an `IdError` into words: "prototype 7 is updated twice".
  - `ApplyKindIds` applies the ids of one kind, and fails with that message.
  - `HeldIn` finds a held prim, or fails with the message that it is not held.
  - `ValuesById` makes a list with one value per id, such as each light's color.
    It takes a value for the ids that no prim holds.
- `accel_update.h`: `PlanAccelUpdate`, which decides whether a device keeps,
  refits or rebuilds a prototype's acceleration structure. A refit resizes the
  boxes of the tree. A rebuild sorts the triangles into boxes afresh. The file
  explains all three, and what an acceleration structure is. A device keeps the
  structure when neither the triangles nor the points changed. It rebuilds the
  structure in four cases, and otherwise refits it:
  - the topology changed, that is, the triangles;
  - the points changed, and the structure was built for tracing alone;
  - the number of motion samples or of points changed;
  - the structure was refitted `kMaxRefits` times in a row, which is 8. The
    boxes may become looser with each refit.

  Each device builds, refits and logs in its own way.
- `frame_camera.h`: `FrameCameraModel`, which makes the camera model of a render
  product. It finds the product's camera in a device's table, by the id that the
  frame parameters give. A device calls it once per product, before it renders
  the product. `MakeCameraModel` of `camera` does the work for one camera
  (`include/umbra/render/backend/camera/camera_model.h`). The header is host
  code, and no single-source file includes it.

The tests are in `tests/device/memory/`.
