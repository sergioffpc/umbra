# memory

The `memory` module holds how a device keeps, by id, the prims that its
commits give it. Every device applies the ids of a change set the same way,
and words what goes wrong in the same message. The module also holds two
things a device derives from the prims it keeps. One is the decision to
keep, refit or rebuild an acceleration structure. The other is the camera
model of a render product.

The CPU and GPU devices share the module. `cpu` links it. The GPU module
sees its headers, and builds `held_prims.cc` and `accel_update.cc` in.
`validation` holds what it checks in the module's id tables. The module
depends on these modules:

- `prim`, for the ids, the change sets and the cameras;
- `product`, for the frame parameters that name a product's camera;
- `camera`, of the render backend, which makes the camera model;
- `quantity`, for the counts of refits and motion samples that decide a
  prototype's update;
- `core`.

Public headers (`include/umbra/device/memory/`):

- `id_table.h`: header-only, for the GPU module too.
  - `IdTable` holds the prims of one kind that a device holds, by id. Each
    prim stays at one address until its id is removed.
  - `ApplyIds` is how every device applies the ids of a change set to an
    `IdTable`. It drops the ids removed. It checks that the table holds each
    id updated, once. It then holds each id added, which must be free, with
    a value made anew for the device to fill. Every id is below the count
    of its kind, an `IdCount`.
  - `ApplyIds` fails with an `IdError`: the rule broken, an `IdFault`, and
    the id.
- `held_prims.h`: how the CPU and GPU devices word what goes wrong with the
  prims they hold, and find and tabulate them by id.
  - `MessageOf` words an `IdError` as the prim's kind, its id and the rule
    it breaks ("prototype 7 is updated twice").
  - `ApplyKindIds` applies a kind's ids with that message.
  - `HeldIn` finds a held prim, or says it is not held.
  - `ValuesById` lays out a value per id, such as each light's color. It
    takes a fallback for an id that nothing holds.

  A change set whose ids do not apply fails the CPU and GPU devices with the
  same message. The GPU module builds `held_prims.cc` in.
- `accel_update.h`: `PlanAccelUpdate`, how every device decides, at an
  update, to keep, refit or rebuild a prototype's acceleration structure,
  and why. It rebuilds the structure in four cases:
  - the topology changes;
  - the structure was built for tracing alone;
  - the number of motion samples or of points changes;
  - the structure was refitted `kMaxRefits` times in a row, 8. Every refit
    loosens its bounds.

  Each device builds, refits and logs in its own way. The GPU module builds
  `accel_update.cc` in.
- `frame_camera.h`: `FrameCameraModel`, the camera model of a render
  product. It finds the frame's camera in a device's id table, by the id
  that the frame parameters name. A device makes the model once per product,
  before it renders the product. `MakeCameraModel` of `camera` makes the
  model of one camera (`include/umbra/render/backend/camera/camera_model.h`).
  The header is host code, and no single-source file includes it.

The tests are in `tests/device/memory/`.
