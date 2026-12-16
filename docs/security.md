# Security

What a user can and cannot expect of umbra in terms of security (its
security requirements), and the assurance case that argues why umbra meets
them. How to report a vulnerability, and which versions are supported, is
in [SECURITY.md](../SECURITY.md). The rules the code follows are in
*Safety rules* of [CONTRIBUTING.md](../CONTRIBUTING.md#safety-rules), and
how umbra is built in [docs/architecture.md](architecture.md).

## Security requirements

### What umbra provides

- **It runs with the user's rights and no more.** umbra needs no
  privileges. The release image runs as the unprivileged user `umbra`
  (UID 65532), with no shell and no package manager
  ([ADR 0005](adr/0005-releases-are-a-chiseled-image.md)).
- **It writes only where it is told to.** A render writes into its own run
  directory, `<root>/<scene>/<settings>/<frames>/`, resumes the run whose
  checkpoint is there, and refuses one that holds other files; it deletes
  none of them
  ([ADR 0030](adr/0030-a-run-writes-into-its-own-directory.md),
  [ADR 0039](adr/0039-a-run-directorys-contents-decide-what-a-run-does.md)).
  `umbra encode` writes its movies beside the frames.
- **It opens the network only when asked.** Without `--cluster`,
  `umbra join` or `--display` (`tev`, or `tev://<host>[:<port>]`),
  umbra neither listens nor connects.
- **It rejects malformed input instead of misbehaving.** The command line,
  cluster names, the messages of a cluster and the mDNS records it receives
  are checked before they are used, and refused with an error that names
  what is wrong. A checkpoint is read back only when it matches the run
  that resumes it.
- **It authenticates the machines of a cluster that has a token.** With a
  cluster token, of `UMBRA_CLUSTER_TOKEN` or of a file only its owner may
  access (`--cluster-token-file`), a coordinator admits only the render
  nodes that prove they hold it, and a render node renders only for a
  coordinator that proves it too, by challenge and response with
  HMAC-SHA-256 over nonces drawn for each connection; the token never
  crosses the network, and a recorded answer is worthless on a later
  connection
  ([ADR 0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)).
  The cryptography is libsodium's; umbra writes none. The token is the one
  secret umbra handles: it is read once at startup, never logged, and its
  bytes are wiped when it is freed.
- **Its releases can be verified.** Each release image is signed with
  cosign, keyless through Sigstore, and carries SLSA build provenance and
  an SPDX SBOM; the README explains how to verify them
  ([Verify the image](../README.md#verify-the-image)).

### What umbra does not provide

- **A cluster without a token is not authenticated, and no cluster is
  encrypted.** Without a token, any machine on the network can join a
  coordinator as a render node and learn the path of its scene and its
  settings, or answer as a coordinator and have a render node open and
  render a scene of its naming; both commands warn of it at startup. With
  one, the token authenticates the two ends when their connection opens,
  but the messages after it are neither encrypted nor authenticated one by
  one: anyone who reads the network sees the scene's path and the images,
  and a peer that can change the traffic in flight can relay a handshake
  and alter what follows it. The films a render node returns are trusted.
  mDNS is never authenticated: any machine can see a coordinator, or
  announce a cluster's name first. Run a cluster on a private network or
  inside a VPN on any network its machines do not trust
  ([ADR 0022](adr/0022-remote-devices-are-reached-over-tcp.md),
  [ADR 0024](adr/0024-workers-find-their-coordinator-by-mdns.md),
  [ADR 0037](adr/0037-render-nodes-are-reached-over-one-tcp-connection.md),
  [ADR 0038](adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)).
  A coordinator also refuses a peer of another build of umbra, a check of
  compatibility, not of identity
  ([ADR 0031](adr/0031-a-cluster-runs-one-build-of-umbra.md)).
- **The images streamed to tev are not encrypted**, over tev's TCP
  protocol.
- **A scene is not a security boundary.** A USD stage is read by
  third-party libraries (OpenUSD, OpenImageIO, OpenEXR, OpenSubdiv,
  MaterialX, Open Shading Language), whose safety umbra inherits. A stage
  may reference any file the user can read, and may ask for any amount of
  memory and time. Render a scene from an untrusted source in the release
  image, with only its directory mounted, and with limits on the
  container's memory and CPU.
- **Denial of service by a peer of a cluster is not prevented.** Message
  sizes are bounded and a silent peer is dropped after its heartbeats stop,
  but a hostile peer on the network can still disturb a render.

## Assurance case

### Threat model

| Asset | Why it matters |
| --- | --- |
| The user's files and machine | umbra reads scenes and writes renders with the user's rights. |
| The rendered images | A render is only as useful as it is correct. |
| The release | Users run the image umbra publishes. |
| The source | Everyone builds on what `develop` and `main` hold. |

| Adversary | What it can do |
| --- | --- |
| The author of a scene | Craft a USD stage, its layers, textures and shaders, to exploit a parser or to exhaust memory and time. |
| A host on the local network | Send bytes to a coordinator or a render node, answer mDNS queries, or join a cluster that has no token. |
| A compromised dependency or build tool | Put code into umbra through a submodule, a GitHub Action or a base image. |
| A malicious contribution | Hide a weakness in a pull request. |

### Trust boundaries

```text
        trusted                          untrusted input, checked at the boundary
  ┌──────────────────┐
  │ the user:        │    files ──►  USD stage and assets, $OCIO config,
  │ command line,    │              checkpoint            (read by umbra and
  │ UMBRA_LOG        │                                     its dependencies;
  │                  │                                     IES profiles and
  │                  │                                     checkpoints fuzzed)
  │                  │
  │      umbra       │  network ─►  mDNS records, cluster frames and
  │                  │  ◄────────   messages              (decoded by umbra,
  │                  │                                     fuzzed)
  └────────┬─────────┘
           │ the devices, through the NVIDIA driver: trusted
```

1. **The user**: the command line and the environment are trusted; they
   are still validated, so that a mistake fails clearly.
2. **Files**: the stage and its assets cross into umbra through Hydra and
   the third-party readers; the checkpoint through `resume`, which refuses
   one that does not match its run.
3. **The network**: every byte from a peer crosses through the framing,
   the handshake and the decoders of `cluster`, `remote` and `discovery`,
   which check it before use. With a cluster token, a peer joins only once
   it has proven it holds it; once joined, the peer is trusted (see
   [What umbra does not provide](#what-umbra-does-not-provide)).
4. **The supply chain**: dependencies, actions and images enter through
   pinned versions that CI checks (see
   [Common weaknesses countered](#common-weaknesses-countered)).

### Secure design principles

The principles of Saltzer and Schroeder, as umbra applies them:

- **Least privilege.** No privileges needed; the release image is chiseled
  and runs as non-root; every workflow starts from no permissions or from
  `contents: read`, and grants a job only the permissions it needs.
- **Fail-safe defaults.** No network unless asked; a render node joins no
  cluster unless named; a run directory that holds files and no checkpoint
  is refused; a checkpoint of another run is refused; a peer of another
  build, or without the cluster's token, is refused at the handshake; a
  token file others can read is refused; a message whose kind is unknown or
  whose length is beyond its kind's limit is refused before its payload is
  read.
- **Economy of mechanism.** One protocol, with fixed little-endian framing
  and a size limit per message kind; no cryptography of its own: three
  functions of libsodium prove the cluster token.
- **Complete mediation.** Every frame header and every message is checked
  on every connection, not only at the handshake.
- **Open design.** Everything, the protocol included, is public; nothing
  relies on being secret but the cluster token itself.
- **Separation of privilege.** A change reaches `develop` and `main` only
  through a pull request that passes the required CI jobs, which the
  branch rulesets enforce, and that the maintainer merges (see
  [GOVERNANCE.md](../GOVERNANCE.md)).
- **Psychological acceptability.** Errors name what is wrong and what to
  do; [apps/umbra/README.md](../apps/umbra/README.md#clusters) states the
  limits above where a user meets them.

### Common weaknesses countered

umbra is C++, so the weaknesses that matter most are those of memory and
concurrency. Each is countered by the compiler, the analyzers, the
sanitizers or the fuzzers, and CI fails on any finding:

| Weakness (CWE) | How umbra counters it |
| --- | --- |
| Out-of-bounds read and write (CWE-125, CWE-787) | `-Wunsafe-buffer-usage` is an error outside regions justified by a `// SAFETY:` comment; libc++ hardening checks preconditions in debug builds; ASan runs the tests; ClusterFuzzLite fuzzes umbra's own parsers of the network's messages, of IES profiles and their TILT data, and of a checkpoint's parts, under ASan and, on pull requests, UBSan. |
| Use after free (CWE-416) | Lifetime annotations and clang's lifetime analysis as errors; ASan. |
| Integer overflow and wraparound (CWE-190) | Implicit conversions are errors; test builds abort on signed and unsigned overflow under UBSan; intentional wrapping uses named helpers. |
| NULL pointer dereference (CWE-476) | Every pointer is non-null unless marked; nullability warnings are errors; the nullability sanitizer runs in test builds. |
| Race conditions (CWE-362) | Clang Thread Safety Analysis as errors; TSan runs the tests; RTSan checks the hot path on every pull request that changes C++ and every push to `develop`. |
| Use of uninitialized memory (CWE-457, CWE-908) | Uninitialized-variable warnings are errors; ASan and UBSan. |
| Uncontrolled resource consumption (CWE-400) | A size limit per message kind and per greeting; timeouts and heartbeats on every connection. |
| Improper input validation (CWE-20) | Inputs are checked at the boundaries above; errors are values (`std::expected`), so a failure cannot be ignored silently. |
| Vulnerable or malicious dependencies (CWE-1104, CWE-1357) | Every dependency is a submodule pinned to a release tag and commit, listed with its license in [third_party/versions.md](../third_party/versions.md), which CI checks; GitHub Actions are pinned by commit; the submodules workflow and Dependabot propose updates weekly, and the submodules workflow reports the pinned toolchain downloads (CUDA, OptiX, ISPC, the prebuilt tools) that have a newer release; OpenSSF Scorecard runs weekly. |

The tools and the rules are listed in *Safety rules* of
[CONTRIBUTING.md](../CONTRIBUTING.md#safety-rules) and in *Safety* of
[docs/architecture.md](architecture.md#safety).
