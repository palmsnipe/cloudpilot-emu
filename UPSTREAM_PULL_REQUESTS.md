# Upstream pull-request plan

The `palm-dev` branch is the working integration branch for this fork. Continue normal local work
there, or on `work/*` branches created from it. Do not open an upstream pull request directly from
`palm-dev`: it intentionally contains several unrelated and dependent features.

Every upstream pull request should use a new `pr/*` branch based on the latest official
`upstream/master`.

## First contribution: native networking for uARM devices

Native NetLib redirection is the first proposed contribution because it gives ARM Palm OS devices
immediate access to host networking without depending on the Zire 72, Palm TX, keyboard, or
automation changes.

The existing implementation is commit `d3c97d51` on `palm-dev`. It currently provides:

- IPv4 TCP and UDP sockets;
- socket open, close, connect, send, receive, and select;
- host-name resolution;
- nonblocking mode, socket error, TCP no-delay, and linger options;
- `--net-native` to enable redirection; and
- `--trace-netlib` for diagnostics.

### Prepare the branch

Keep the integration branch unchanged and create the PR branch from current upstream:

```sh
git status --short
git fetch upstream
git switch -c pr/uarm-native-network upstream/master
git cherry-pick d3c97d51
```

The commit was originally based on CloudPilotEmu 2.1.8. Resolve conflicts against current
upstream carefully; do not resolve them by merging all of `palm-dev`.

### Review and clean up

Before publishing the branch:

1. Confirm that intercepted NetLib traps, argument offsets, return values, byte order, and Palm OS
   error mappings match the Palm OS SDK definitions.
2. Check socket cleanup on normal exit, failed startup, session restart, and partial socket-open
   failures.
3. Review blocking, nonblocking, timeout, and `select` behavior.
4. Check portability. The implementation currently uses POSIX networking headers and APIs; the PR
   must either preserve all upstream native targets or state and enforce the supported targets.
5. Ensure unsupported NetLib calls fall through to existing emulation without corrupting state.
6. Run the formatter used by upstream and keep unrelated formatting out of the diff.

For easier review, split the imported change into two commits if the separation remains clean after
porting:

1. NetLib redirection core, trap dispatch, and build integration.
2. Native frontend configuration, `--net-native`, `--trace-netlib`, and lifecycle cleanup.

### Validation

At minimum:

- build both `cloudpilot-emu` and `cp-uarm`;
- build the WebAssembly and embedded web targets to catch shared-source regressions;
- boot an ARM Palm OS session with networking disabled and confirm unchanged behavior;
- boot with `--net-native` and test DNS resolution;
- test TCP connection, send, receive, timeout, and close;
- test UDP if it remains advertised as supported;
- exercise nonblocking sockets and `select`;
- run an HTTP client; and
- run PalmTLS or the TLS tester to verify a realistic encrypted connection.

Use `--trace-netlib` while diagnosing failures, but make sure normal operation remains quiet.

### Publish for review

After the branch is clean and tested:

```sh
git push -u origin pr/uarm-native-network
```

Open a draft pull request from `palmsnipe:pr/uarm-native-network` to
`cloudpilot-emu:master`. The description should explain the user problem, supported NetLib subset,
platform support, known limitations, and test evidence. Keep it as a draft until the diff and
runtime behavior have been reviewed locally.

## Later contributions

After networking, the tentative order is:

1. uARM native keyboard input;
2. uARM web keyboard input;
3. the ARM branch-handling fix, separated from extra diagnostics;
4. automation and pen-stroke support;
5. Zire 72 base support;
6. Zire 72 camera, preview, SD, and audio as dependent follow-ups; and
7. Palm TX support.

Re-evaluate this order after each upstream response. Avoid preparing dependent hardware PRs until
their prerequisite is accepted or the maintainer explicitly requests a stacked review.
