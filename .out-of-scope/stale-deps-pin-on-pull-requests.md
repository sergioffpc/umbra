# A stale deps pin that passes a pull request

CI fails a pull request whose deps image inputs changed while the pinned tag
in the repository still names the old image. It does not warn and go on.

## Why this is out of scope

The failure is short-lived and corrects itself. When the inputs of the deps
image change, the `deps` workflow builds the image, commits the new pin to the
pull request's branch and dispatches CI on that commit. The red run stays on a
commit that is no longer the head of the pull request, and the run on the pin
commit is the one that counts.

The two ways out the request offers lose more than they save:

- A warning on pull requests, with a failure only on `develop` and `main`,
  lets a pull request be squashed while its pin is stale, for example after
  the deps build failed. `develop` then breaks after the merge, where it is
  harder to see and to fix.
- Using the tag computed from the inputs in place of the pinned one gains
  nothing: that image is published only when the `deps` workflow finishes, so
  the jobs that need it fail anyway.

A clearer message on the failing step, which says to wait for the pin commit,
is welcome.

## Prior requests

- #1643: "Simplify CI: a stale devcontainer pin does not fail a pull request"
