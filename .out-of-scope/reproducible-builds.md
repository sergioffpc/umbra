# Bit-for-bit reproducible builds

umbra does not verify that two builds of the same commit produce the same
bytes, and does not work toward it. CI runs no second build to compare
against, and no `diffoscope`. The release image uses no `SOURCE_DATE_EPOCH`
and no Ubuntu archive snapshot.

## Why this is out of scope

A reproducible build proves where a release came from. Anyone who rebuilds
the release from its source can confirm that the published binary came from
that source. They need not trust the machine that built it. umbra answers
that question another way. The release workflow signs the release image
with cosign, under the identity of the workflow. It also attests the
image's SLSA build provenance and its SPDX SBOM. These prove that umbra's
release workflow built the image from a given commit. Trust rests on
GitHub's builders rather than on independent rebuilds. umbra has a single
maintainer, and its users do not rebuild releases to check them. For such
a project, that trust is enough.

Reproducibility costs no features: the build info embeds no date, host or
user. It does cost work of unknown size, and a lasting constraint:

- every shipped dependency would have to build reproducibly too, and some
  embed dates or paths in their builds;
- the release image would need fixed timestamps on its layers, and the
  Ubuntu packages that Chisel cuts pinned to an archive snapshot;
- CI would build the release twice, cold, on a schedule. Any new dependency
  or code generator that embeds a time or a path would break it.

None of that makes umbra better for its users. The attestation gives the
provenance umbra needs.

The consequence: the OpenSSF Best Practices silver criterion
`build_repeatable` stays Unmet. umbra does not hold the silver badge while
the criterion is Unmet.

## Prior requests

- #492: "Verify that builds are reproducible bit for bit"
