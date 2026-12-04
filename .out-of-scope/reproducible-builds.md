# Bit-for-bit reproducible builds

umbra does not verify that two builds of the same commit produce the same
bytes, and does not work toward it: no second build in CI to compare
against, no `diffoscope`, no `SOURCE_DATE_EPOCH` or Ubuntu archive snapshot
for the release image.

## Why this is out of scope

A reproducible build lets anyone who rebuilds a release from its source
confirm that the published binary came from that source, without trusting
the machine that built it. umbra already answers that question another way.
The release workflow signs the release image with cosign under the identity
of the workflow, and attests its SLSA build provenance and its SPDX SBOM.
That proves the image was built by umbra's release workflow from a given
commit. Trust rests on GitHub's builders rather than on independent
rebuilds, and for a project with a single maintainer, whose users do not
rebuild releases to check them, that is enough.

Reproducibility does not cost features: the build info already embeds no
date, host or user. It does cost work of unknown size and a lasting
constraint:

- every shipped dependency would have to build reproducibly too, and some
  embed dates or paths in their builds;
- the release image would need its layers' timestamps fixed and the Ubuntu
  packages Chisel cuts pinned to an archive snapshot;
- CI would build the release twice, cold, on a schedule, and any new
  dependency or code generator that embeds a time or a path would break it.

None of that makes umbra better for its users, and the provenance it needs
is already attested.

The consequence: the OpenSSF Best Practices silver criterion
`build_repeatable` stays Unmet, and umbra does not hold the silver badge
while it does.

## Prior requests

- #492: "Verify that builds are reproducible bit for bit"
