# BLX LR hardware test

This Palm OS 5 application tests the ARMv5 register-alias behavior of
`BLX LR`. It is intended for physical ARM-based Palm OS devices and for
comparison with CloudpilotEmu. It has been tested on a Tungsten E2 and a
Palm TX.

The ARMlet:

1. saves the ARMlet caller's return address;
2. puts the address of a Thumb target into `LR`;
3. initializes the result to failure;
4. executes the exact instruction `BLX LR`;
5. sets the result to success only inside the original Thumb target; and
6. returns safely to Palm OS.

If the CPU snapshots the incoming `LR` before writing the link address, the
application shows **BLX LR: PASS**. If it writes and then rereads `LR`, it
skips the Thumb target and shows **BLX LR: FAIL**.

## Build

From this directory:

```sh
make test
```

The installable application is written to:

```text
build/BlxLrTest.prc
```

The default build expects `palm-toolchain` beside the CloudpilotEmu checkout.
Set `PALM_TOOLCHAIN_ROOT` or `PALM_TOOLCHAIN_PREFIX` to use another location.

## Physical-device procedure

1. Install `BlxLrTest.prc`.
2. Launch **BLX LR Test**.
3. Record whether the alert says **PASS**, **FAIL**, or **ERROR**.
4. Photograph the alert if possible and record the E2 ROM version.

The application does not modify preferences, databases, or storage. It loads
one embedded ARMlet, executes it once, displays the result, and exits.
