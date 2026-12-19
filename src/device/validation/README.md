# validation

The `validation` module holds the change set check, which checks each
change set before any device commits it. A change set that the render
delegate gets wrong then fails the commit, with a message that names the
first inconsistency. Without the check, a device would render the wrong prim
instead.

The committer of `commit` runs the check when the `device` component logs
at debug level (`include/umbra/render/frontend/commit/ledger.h`). The module
depends on these modules:

- `prim`, for the change sets and the render data they view;
- `memory`, for the id tables that hold what the check keeps of each prim;
- `core`, `quantity`, `diagnostic` and `math`.

Public headers (`include/umbra/device/validation/`):

- `change_set_check.h`: `ChangeSetCheck`, which checks each change set
  before any device commits it. It checks the change set against what the
  change sets before it gave:
  - ids are in range;
  - an id removed or updated is held, and an id added is free;
  - an update carries only the members its change flags name;
  - cross-references resolve;
  - sizes and alignment are right.

  It logs what it checked as the `device` component, at debug level. The log
  line carries a digest of what the check holds, which does not depend on
  the ids. The check computes the digest by walking each prim's member
  lists (`include/umbra/contract/prim/members.h`).

Private headers (`src/device/validation/`) are the parts of the change set
check:

- `check_state.h`: the record the check holds of each prim from the change
  sets before;
- `check_prototype.h`: the rules a prototype's content keeps;
- `check_replaced_prims.h`: the rules of the kinds replaced whole, a
  material network, a light, a camera and a texture;
- `check_result.h`: what a rule gives;
- `check_digest.h`: the digest of a prim.

The tests are in `tests/device/validation/`.
