# Fewer supply-chain checks

umbra keeps its nightly repeatable build, the OpenSSF Scorecard, CodeQL, and
the signatures and attestations of its releases.

## Why this is out of scope

The nightly run and the release run the same jobs, on purpose: whatever would
fail a release fails the night before, when it is cheap to fix. Moving the
repeatable build to the release alone breaks that.

The Scorecard gives the badge in README.md, and the OpenSSF Best Practices
badge asks at its higher levels for repeatable builds, signed releases and
static analysis. `codeql.yml` exists so that Scorecard's static analysis check
covers release pull requests. The signatures and attestations of a release
are decisions of docs/adr/0005-releases-are-a-chiseled-image.md and
docs/adr/0029-linux-arm64-is-a-native-target.md, and
README.md tells users how to verify them.

The cost the request weighs is code that already exists and runs only at
night. What it would give up is part of the evidence a user has that the
image is the one built from the source.

The severity at which Grype fails a release run is a separate question, and
may be raised on its own.

## Prior requests

- #1649: "Simplify the supply-chain checks: no nightly repeatable build, no Scorecard, Grype fails from high"
