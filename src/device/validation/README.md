# validation

The `validation` module holds the change set check. The check finds a mistake in
what the devices are told to render, before any device acts on it.

A device keeps its own copy of the scene. At each commit, the render delegate
sends it a change set: the prims added, updated and removed, each named by an
id. A change set is right only if it fits the ones before it. For example, it
must not remove a material that a mesh still reads. A device that commits a
wrong change set may render the wrong prim, and nothing says so. The check fails
the commit instead, with a message that names the prim and what is wrong with
it.

The committer of `commit` runs the check when the `device` component logs at
debug level (`include/umbra/render/frontend/commit/ledger.h`).

## How a check runs

1. **Log.** The check logs what the change set holds.
2. **Ids.** It copies its record of the prims, and applies the ids to the copy.
   A prim removed or updated must be there, and the id of a prim added must be
   free.
3. **Values.** It checks each prim that the change set gives. The arrays have
   the right sizes and are aligned, and the prims that it reads are there.
4. **References.** It checks that no prototype has lost a material, that no
   material or light has lost a texture, and that no dome light has lost a
   portal.
5. **Keep.** When all of this holds, the copy becomes the record. The check logs
   how many prims it holds, with a digest of them: one number, which is equal
   for two renders of the same scene.

A check that fails drops the copy, and keeps the record it had.

## The module

The module depends on these modules:

- `prim`, for the change sets and the render data they view;
- `memory`, for the id tables that hold what the check keeps of each prim;
- `core`, `quantity`, `diagnostic` and `math`.

Public header (`include/umbra/device/validation/`):

- `change_set_check.h`: `ChangeSetCheck`, which checks each change set. This
  file owns what the check looks for, and when it runs.

Private headers (`src/device/validation/`):

- `check_state.h`: the record that the check keeps of each prim, and the digest
  of all of them, which does not depend on their ids;
- `check_digest.h`: how the values of a prim become a digest. It walks each
  prim's member lists (`include/umbra/contract/prim/members.h`);
- `check_prototype.h`: the rules for a prototype, added whole or updated in
  part;
- `check_replaced_prims.h`: the rules for the prims always given whole: a
  material network, a light, a camera and a texture;
- `check_result.h`: what a rule answers.

The tests are in `tests/device/validation/`.
