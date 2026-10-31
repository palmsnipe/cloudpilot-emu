# PXA270 C0 emulation accuracy audit

Audit date: 2026-10-28

Code examined: `f51dd9a70abe21bf26132ad46ea082a393d044f0`

Status: **repairs in progress; the implementation is not yet processor-conformant.**

This is a repair and verification inventory, not a claim that every instruction and
register has been validated. The repository selects its PXA270 implementation for
Palm TX and Zire 72 (`deviceGetSocRev()` returns 2); its stated target is PXA270
**C0**. Other physical device steppings have not been measured. This report treats
CPU architecture, on-chip peripherals, device integration, and saved states as
separate parts of the emulation.

The original audit's highest-risk demonstrated problems were unrestricted MMU
reads, a host crash on an MMU fault, a DMA hang, incorrect `ADCS` flags, and
incomplete saved states. Those specific failures have been repaired and tested;
several broader emulation and hardware-coverage gaps remain open. The items below
retain the original evidence and record repair status. Source references in this
file are relative to the repository root.

## References and evidence rules

1. [Intel PXA27x Processor Family Developer's Manual, April 2004, order 280000-001](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf),
   particularly [chapter 2 and Table 2-3](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=62),
   the individual peripheral chapters, and the reset and memory maps. For C0 it
   distinguishes the CP15 CPU ID `0x69054114` from the JTAG ID `0x49265013`.
   The [January 2006 revision, order 280000-003](https://docs.toradex.com/100211-colibri-arm-som-pxa270-technical-reference-manual.pdf)
   was also checked for UART line-status/FIFO-error rules, DMA EOR behavior,
   reset sensitivity and PI-domain retention during the 2026-10-30 follow-up
   below. The UART FIFO-error and DMA EOR wording agrees between the revisions;
   this is not a complete comparison of the two manuals.
2. [Intel XScale Core Developer's Manual, January 2004, order 273473-002](https://www.ece.ucdavis.edu/~akella/282S05/XScale%20Core%20Developer%20Manual.pdf).
   Use with the PXA27x implementation options; this is an XScale/ARMv5TE core,
   not a generic ARM9 or the older PXA255 chip as a whole. See the
   [cache type table](https://www.ece.ucdavis.edu/~akella/282S05/XScale%20Core%20Developer%20Manual.pdf#page=82)
   and [process ID section](https://www.ece.ucdavis.edu/~akella/282S05/XScale%20Core%20Developer%20Manual.pdf#page=91).
3. [ARM Architecture Reference Manual, DDI 0100I](https://documentation-service.arm.com/static/5f8dacc8f86e16515cdb865a),
   for ARMv5TE instruction and exception behavior, subject to the Intel-specific
   implementation options.
4. [Intel PXA27x Series Specification Update](https://www.manualslib.com/manual/77739/Intel-Pxa27x-Series.html).
   Identify the applicable C0 errata and software workarounds before certifying a
   particular physical stepping. The errata have **not** been exhaustively checked.
5. Intel's Wireless MMX programmer's guide, order **251793**, is cited by the
   PXA27x manual but was not obtained for this audit. The available
   [Intel Wireless MMX architecture paper](https://dihana.cps.unizar.es/proceedings/ICASSP/2003/pdfs/02-00305.pdf)
   is an overview, not a substitute for the full instruction specification.


6. [palmOne Zire 72 User Guide, v1.1](https://cybarcode.com/sites/cy/files/manuals/palm/zire_72_user_manual.pdf),
   chapter 6, printed pp. 102–110 (PDF pp. 124–132), for SD/SDIO/MMC support,
   Card Info and the device's own card formatter. This guide does not specify
   an exact maximum card capacity or every supported FAT/layout combination.
7. [SD Association capacity overview](https://www.sdcard.org/developers/sd-standard-overview/capacity-sd-sdhc-sdxc-sduc/),
   for the distinction between standard-capacity SD (FAT12/16, up to 2 GB),
   SDHC (FAT32) and SDXC (exFAT). The protocol-class limit alone does not
   establish the Zire's maximum supported card capacity.
8. [SD Memory Card File System Specification, Part 2, v1.0](https://images-na.ssl-images-amazon.com/images/I/71W6MuO2KnL.pdf),
   §§2.3/3.1 and Annexes B–D, for MBR, BPB, media byte and allocation geometry;
   and [Physical Layer Simplified Specification, Part 1, v2.00](https://chlazza.nfshost.com/docs/Simplified_Physical_Layer_Spec.pdf),
   §5.3.2 and Table 5-15, for standard-capacity CSD fields and FILE_FORMAT.
   The latter document is used for its legacy CSD definition, not as evidence
   that the Zire supports SDHC.
9. [Intel PXA270 Electrical, Mechanical, and Thermal Specification, order 280002-003](https://media.digikey.com/pdf/Data%20Sheets/Intel%20PDFs/PXA270.pdf),
   Table 4-2 and §6.2.6.1, for pin hold, pad exceptions, pull states and deep-sleep
   supply-dependent behavior. This is the PXA270 pin reference, rather than a
   PXA271/272 package pinout. Electrical timing and special pad overrides are
   not certified by the digital GPIO tests below. The timed-input follow-up uses
   [revision 280002-006](https://docs.toradex.com/100210-colibri-arm-som-pxa270-electrical-mechanical-specification.pdf),
   §6.2.4, Figure 6-4 and Table 6-5 (printed p. 6-5), for GPIO reset pulse timing.

Dynamic probes exercise this repository's CPU and devices directly. An independent
QEMU 9.2.4 `pxa270-c0` CPU running on an `integratorcp` board was used as a
supplementary CPU comparison; it is neither a PXA270 board nor physical hardware.
It agrees on the sample `ADCS` V flag and CPU ID. Its Wireless MMX saturating
arithmetic is explicitly incomplete in
[QEMU's own helper](https://github.com/qemu/qemu/blob/v9.2.4/target/arm/tcg/iwmmxt_helper.c),
so a QEMU disagreement alone is not evidence of a Cloudpilot bug. Its reported
cache type also differs from the Intel manual, so independently confirm the exact
cache-type word on C0 hardware before relying on it.

**Evidence labels:** “reproduced” means the behavior was run against this checkout;
“source-confirmed” means a direct code/spec comparison without an independent
runtime test; “gap” means an intentionally absent or materially incomplete
feature. The labels do not imply physical-hardware validation.

## Reproducing the audit

With the normal uARM test build dependencies and Clang installed:

```sh
./tools/pxa270-audit/run.sh
./tools/pxa270-audit/run.sh --hazards
```

The first command builds and runs the diagnostic probes. The second additionally
runs the originally crashing or hanging cases in separate subprocesses with a
three-second timeout. These probes **print observations and expected results**;
they are an investigation tool, not a pass/fail conformance suite. They deliberately
exercise the audited paths, including paths already repaired. They build in a temporary directory, except
for the ordinary `src/uarm/.build-test` objects and test executable. The CPU probe
uses the CPU ID selected by `pxa_identity.h`, but constructs a minimal CPU
rather than booting an entire Palm machine. The timer probe invokes the internal
MMIO callback directly; those are not wall-clock measurements. CPU probing uses AddressSanitizer
and UndefinedBehaviorSanitizer.

To exercise physical power-off, wake, application launch, and restoration of a
session saved while asleep, build the native emulator and run the following for
each device using a private, initialized ROM-backed session and a Palm toolchain:

```sh
python3 scripts/uarm-power-regression.py --device tx \
  --session /path/to/private-tx.session --toolchain-root /path/to/palm-toolchain
python3 scripts/uarm-power-regression.py --device zire72 \
  --session /path/to/private-zire72.session --toolchain-root /path/to/palm-toolchain
```

Pass `--initial-tap X Y` if the saved session requires a tap before it is ready,
and `--reset` to exercise the ROM's normal keypad initialization instead of the
saved configuration. The script preserves the input session but writes a copy
containing private device data and logs to its output directory.

The existing `scripts/uarm-device-regression.py` also accepts `--power-cycle`
to run its audio, alarm, MIDI and touch tests after wake. The optimized module
can be exercised in a browser-like Node environment with
`scripts/uarm-wasm-regression.py`, using the same device, session, toolchain and
optional initial-tap arguments. Pass `--skip-power-cycle` to compare with an
otherwise identical run without sleep/wake.

To reproduce the supplemental comparison, install `arm-none-eabi-gcc` and a
QEMU with the `pxa270-c0` CPU model (the audit used upstream QEMU 9.2.4), then run:

```sh
QEMU_PXA=/path/to/qemu-system-arm ./tools/pxa270-audit/run-qemu.sh
```

The QEMU 11.1.2 installation available during the repair pass does not expose
`pxa270-c0`, so the earlier QEMU 9.2.4 comparison could not be repeated with
that installation. Use a QEMU build that provides the named model.

The first guest reports the `ADCS` overflow flag. The second prints WOR, byte ADD,
and unsigned-saturating byte ADD results. On QEMU 9.2.4 the third case incorrectly
matches the wrapping ADD (`02464466 87878787`); saturation of these input lanes
requires `0246ffff ffffffff`. This is recorded as a limitation of the comparator,
not a Cloudpilot defect.

The existing `make -C src/uarm test` suite passed **49 tests in 9 suites** on the
audited checkout. It does not establish broad CPU, MMU, or PXA270 peripheral
conformance. The custom probes sampled 20,000 ADD/ADC/SUB/SBC cases, 10,000
Wireless MMX byte-add data cases, a few ARM/Thumb/control paths, selected MMU
permissions and peripheral registers. These numbers do not represent exhaustive
instruction coverage.

After these repairs, the uARM suite passed **132 tests in 14 suites** with Clang
AddressSanitizer and UndefinedBehaviorSanitizer. The five original crash/hang
probe processes exited successfully, and the optimized native
`make -C src/uarm bin` build passed. The optimized uARM WebAssembly build and
its six jump-table optimizer tests also passed. In a browser-like Node runtime,
both supplied ROM sessions passed the optimized WebAssembly power-cycle, audio,
preferences, alarm, MIDI and touch tests. A full browser runtime test has not
been performed.

On the resulting native build, the supplied Palm TX and Zire 72 ROM-backed
sessions both passed audio, preferences, scheduled alarm, MIDI, touch,
save/restore and host-mute checks. The physical power-button regression passed
on both devices, including power-off, wake, launching an application, and wake
from a snapshot taken while asleep. The supplied legacy sessions passed directly
and after a guest reset. Separate cold boots from the Zire 72 NOR and from the
Palm TX NOR with its existing NAND reached the digitizer setup and Preferences
screens respectively. These exercises do not establish physical-hardware or
complete processor conformance.

Zire 72 touch runs with concurrent emulator or build work have recorded a drag
as an unmoved contact or missed a gesture; other runs of the same regression passed. The cause has not
been established, so touch timing remains an open validation issue rather than
a certified pass.

### Verification pass (2026-10-28)

Review and a new regression exposed an instruction-cache tag truncation
(PXA-040). The test failed before the one-line tag-type repair and passed
afterward; the sanitizer suite then passed **133 tests in 14 suites**. The
optimized native and WebAssembly builds and all five hazard probes passed
after this repair. The six jump-table tests also passed in this verification
pass. Both devices then passed the full native post-power-cycle regression
and the optimized WebAssembly power-cycle, audio, alarm, MIDI and touch checks.
These ROM regressions were run sequentially, without concurrent builds.
After the cache repair, both devices also passed a fresh power-off, wake,
application-launch and sleeping-session restore run following a guest reset.

Both supplied sessions passed a fresh physical power-button and sleeping-session
restore run before the cache repair. These ROM tests assert LCD off/on and
successful application launch, while the focused SoC tests directly assert
power-mode entry, wake, reset and retention. A fresh native Zire regression
recorded only five of the six expected gestures while a test build was running,
so the touch issue remains open. Passing runs do not supersede that failure.
The Zire SD UI symptom was also repeated after the cache repair from the saved
launcher session: tapping Card Info after insertion left the launcher visible.
PXA-037 therefore remains open.

### Continuation after verification (2026-10-28)

The verified repair batch was committed as `a2d58aa0`. A full pre-audit build
then confirmed that the Zire SD UI failure predates that batch (PXA-037).
Further DMA review against the PXA27x AC97 chapter reproduced ignored DMA
disable and missing EOC behavior, plus a host-buffer overwrite on accepted
halfword FIFO reads (PXA-041/042). Three new regressions failed before their
repairs; all **139 tests in 14 suites** pass afterward under AddressSanitizer
and UndefinedBehaviorSanitizer, including additional descriptor and snapshot
boundary tests. The optimized native and WebAssembly builds also pass, and
all five original hazard probes exit successfully.
Both supplied ROM sessions passed a fresh full native regression after a power
cycle: audio, preferences, scheduled alarm, MIDI, touch, snapshot restore and
host mute. Both also passed fresh optimized WebAssembly power-cycle, audio,
preferences, alarm, MIDI and touch checks in the browser-like Node environment.
These ROM runs were sequential and had no concurrent builds. PXA-039 remains
open despite these passing touch runs. A fresh Zire SD insertion check after
the AC97 repairs still left the launcher visible after tapping Card Info, so
PXA-037 also remains open.

## Prioritized repair inventory

Entries retain the original audit evidence. Repair status is recorded below each
heading. Priority is impact on functionality, not proof that a specific
Palm application reaches the behavior. File line numbers describe the audited
revision and may move during repairs.

### PXA-001 — MMU does not enforce read or instruction-fetch permissions

**Repair status (2026-10-28):** Fixed: section and page permissions are checked for reads and writes, including
warm instruction-cache fetches and current CPU privilege. Section domain faults
now use status 9. Regression coverage: `PxaMmuTest` covers AP/S/R, manager and
no-access domains, TLB hits, page fault codes, and warm-cache privilege changes.

**Priority: critical. Evidence: reproduced.** [`MMU.cpp:71`](../src/uarm/uarm/MMU.cpp#L71),
[`MMU.cpp:225`](../src/uarm/uarm/MMU.cpp#L225),
[`MMU.cpp:254`](../src/uarm/uarm/MMU.cpp#L254),
[`icache.cpp:134`](../src/uarm/uarm/icache.cpp#L134).

With a domain-3 section configured as no access, the probe reports `read_ok=1`
and `write_ok=0`. With a client domain, AP=0, S=R=0 and user privilege, it again
permits the read. Only writes call the permission checker, on both initial page
walks and cached translations. Fetch also asks the MMU for privileged access
unconditionally. Writes to no-access *sections* report FSR `0x38`, whereas the
section domain-fault code is `0x39` (domain 3 plus status 9). Intel's XScale fault
status table and the ARM domain/AP tables specify the expected result.

**Repair / acceptance:** implement domain/AP/S/R permissions for reads, writes,
and instruction fetches, carry the real privilege into fetches, and return the
correct section/page fault status. Test both TLB misses and hits, all AP and domain
settings, privilege changes with a warm instruction cache, and precise prefetch
and data abort state. Preserve the different PXA/ARM page formats.

### PXA-002 — Coprocessor memory fault can crash the host

**Repair status (2026-10-28):** Fixed the null fault-status dereference and
propagated Wireless MMX memory failures as guest data aborts with current CPU
privilege, fault address and status. Doubleword loads do not partially update the
register on the second fault. `Pxa270CpuTest` checks translation and user permission
faults, FAR/FSR, abort LR and the separate undefined-instruction path.

**Priority: critical. Evidence: reproduced.** [`CPU.cpp:725`](../src/uarm/uarm/CPU.cpp#L725),
[`CPU.cpp:800`](../src/uarm/uarm/CPU.cpp#L800),
[`CPU.cpp:1080`](../src/uarm/uarm/CPU.cpp#L1080).

`cpuMemOpExternal()` passes a null fault-status pointer; on a translation fault the
MMU path writes through it. `run.sh --hazards` reports an ASan null write from
`cpuMemOpExternal` and the subprocess aborts. Wireless MMX memory operations use
this accessor. The current coprocessor callback also uses a boolean for both bad
instructions and failed memory accesses, so correct guest data-abort propagation
requires more than a null check.

**Repair / acceptance:** return fault information safely to the instruction
handler and take the correct guest data abort, including FAR/FSR, PC and writeback
semantics. Test LDC/STC faults and invalid coprocessor opcodes separately, for
both read and write and for the applicable instruction forms.

### PXA-003 — Valid memory-to-memory DMA can hang the emulator

**Repair status (2026-10-28):** Fixed for the reported hang: width-zero memory copies support aligned and
byte-aligned transfers, stopped/error channels exit their burst loop, and each
scheduler invocation bounds work on circular descriptor chains. Regression
coverage: `PxaDmaTest` exercises copies, errors and a circular chain. Complete
peripheral-width/trailing-byte and hardware timing validation remains open.

The controller now accepts per-transaction valid-byte counts and end-of-receive
events from UART and SSP. EOR status, interrupt masking, descriptor jump and
stop behavior are covered by tests. Other peripherals, descriptor compare/branch
combinations, bus arbitration and detailed timing still require validation.

**Priority: critical. Evidence: reproduced.** [`pxa_DMA.cpp:192`](../src/uarm/uarm/pxa_DMA.cpp#L192),
[`pxa_DMA.cpp:269`](../src/uarm/uarm/pxa_DMA.cpp#L269).

Intel [Table 5-7](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=210)
uses `DCMD[WIDTH]=00` for memory-to-memory transfers. The probe programs aligned
source `0x1000`, target `0x2000`, length 4, incrementing addresses, no descriptor,
and width 0. The implementation treats width 0 as a bus error except for camera
FIFO addresses, stops the channel without consuming the length, and its unpaced
burst loop continues forever. The isolated DMA probe times out.

**Repair / acceptance:** support the documented memory and internal-bus transfer
width/alignment rules and terminate burst loops when a channel stops or faults.
Test successful memory-to-memory copies of varied lengths, `DALGN`, descriptors,
invalid addresses, bus errors and no-flow-control termination. Keep the camera FIFO
case working.

### PXA-004 — ADCS sets the signed-overflow flag incorrectly

**Repair status (2026-10-28):** Fixed: ADCS uses the signed-overflow helper. `Pxa270CpuTest` compares 5,000
deterministic operands and carry inputs against a signed 64-bit oracle.

**Priority: high. Evidence: reproduced and compared with QEMU PXA270 C0.**
[`CPU.cpp:1612`](../src/uarm/uarm/CPU.cpp#L1612).

`ADCS 0x80000000, 0` with carry-in 0 yields `0x80000000`; N is set and V must be
clear. The emulator reports NZCV `0x90000000` instead of `0x80000000`. The code
calls an overflow helper but discards its result and derives V from an unsigned
64-bit shift. In the deterministic sample, 2,569 of 5,000 ADCS cases had incorrect
flags; ADD, SUB and SBC had zero mismatches in 5,000 cases each.

**Repair / acceptance:** use an ARMv5TE-correct signed overflow calculation for
all carry inputs; add boundary, conditional-branch and randomized regression tests.

### PXA-005 — CP15 reports the JTAG ID as the processor ID

**Repair status (2026-10-28):** Fixed: the PXA270 C0 CP15 ID is `0x69054114`; older revision values are
unchanged. `Pxa270CpuTest` executes the CP15 ID read and checks revision selection.

**Priority: high. Evidence: reproduced with the constructor's current value.**
[`soc_PXA.cpp:56`](../src/uarm/uarm/soc_PXA.cpp#L56),
[`soc_PXA.cpp:98`](../src/uarm/uarm/soc_PXA.cpp#L98).

`MRC p15,0,Rd,c0,c0,0` reports `0x49265013`. Intel Table 2-3 assigns that to C0
JTAG; C0 CPU ID is `0x69054114`. Guest identification and feature selection can
therefore be wrong. The intended stepping is the one stated in the source; actual
Palm hardware stepping remains to be checked.

**Repair / acceptance:** use the C0 CP15 value, keep JTAG identification separate,
and test the guest instruction as well as PXA255/PXA260 identities and device
boot compatibility.

### PXA-006 — Alignment-control bit is ignored

**Repair status (2026-10-28):** The A bit now reads back correctly and controls
alignment faults. With A clear, ARMv5 word stores and multiple loads use aligned
addresses, while single-word loads rotate the aligned data. `Pxa270CpuTest`
checks control readback, unaligned LDR/STR/LDM and the enabled alignment fault.
Unaligned halfword and doubleword instruction results remain architecturally
unpredictable and are not claimed as hardware-verified.

**Priority: high. Evidence: reproduced.** [`cp15mmu.cpp:88`](../src/uarm/uarm/cp15mmu.cpp#L88),
[`CPU.cpp:706`](../src/uarm/uarm/CPU.cpp#L706).

After a guest clears CP15 control A, reading control still returns A=1, and a
word access at `0x1001` is rejected. The XScale control register permits disabling
alignment checking. The code remembers A but forces it on in readback and performs
an unconditional alignment check.

**Repair / acceptance:** implement A readback and the ARMv5/XScale unaligned
behavior for each instruction and access width; test aligned and unaligned
loads/stores with A both set and clear, including correct rotated results and
faults where applicable. Do not silently substitute ARMv6 unaligned semantics.

### PXA-007 — FCSE/PID virtual-address remapping is disabled

**Repair status (2026-10-28):** FCSE is applied before MMU/TLB lookup for all
MMU clients. PID changes invalidate the virtual instruction cache, and the PID is
restored from CPU snapshots and reset on CPU reset. `PxaMmuTest` and
`Pxa270CpuTest` check low/high address mapping, data and instruction fetch after
PID changes, and the modified fault address. More complete cache/TLB timing and
hardware verification remain open.

**Priority: high. Evidence: source-confirmed.** [`CPU.cpp:37`](../src/uarm/uarm/CPU.cpp#L37),
[`CPU.cpp:715`](../src/uarm/uarm/CPU.cpp#L715),
[`CPU.cpp:3511`](../src/uarm/uarm/CPU.cpp#L3511).

The PID register is writable, but `SUPPORT_FCSE` is not enabled. XScale applies
PID bits to qualifying low virtual addresses before cache and translation lookup.
The disabled instruction-fetch code also references an undefined `fetchPc` and
passes the original PC to the cache, so merely defining the macro is insufficient.

**Repair / acceptance:** implement the XScale PID rules for instruction and data
addresses, including cache/TLB identity, faults and PID changes; compare low and
high address behavior and validate save/restore. Avoid changing guest-visible PC.

### PXA-008 — Immediate operand rotation has undefined host behavior

**Repair status (2026-10-28):** Fixed: the rotate helper handles zero and masks the shift count.
`Pxa270CpuTest` executes zero and nonzero rotated immediates under UBSan.

**Priority: high. Evidence: reproduced by UBSan.** [`CPU.cpp:206`](../src/uarm/uarm/CPU.cpp#L206).

The rotate helper shifts a 32-bit value by 32 when rotation is zero. Common ARM
immediate instructions trigger this undefined C++ operation. The sampled build
happened to produce expected values, so no particular release misexecution has
been demonstrated.

**Repair / acceptance:** special-case zero or use a defined rotate; test zero,
nonzero and boundary rotations under UBSan and optimized native/Wasm builds.

### PXA-009 — Cache type register advertises the wrong cache size

**Repair status (2026-10-28):** Fixed to the Intel-manual-derived 32 KiB encoding `0x0b1aa1aa` for PXA270,
without changing the older processor values. `Pxa270CpuTest` checks CP15 readback.
Physical C0 confirmation of the full encoding remains desirable.

**Priority: medium. Evidence: source-confirmed against Intel manuals.**
[`soc_PXA.cpp:100`](../src/uarm/uarm/soc_PXA.cpp#L100),
[`cp15mmu.cpp:79`](../src/uarm/uarm/cp15mmu.cpp#L79).

The configured cache type is `0x0b16a16a`: its Dsize and Isize fields are both 5,
which XScale Table 7-5 describes as 16 KiB. The PXA27x manual describes 32 KiB
instruction and data caches, and says the cache configuration matches PXA255.
Using the generic XScale table, the corresponding field correction yields
`0x0b1aa1aa`; verify the complete word against PXA270 C0 hardware because QEMU
9.2.4 reports a conflicting value.

**Repair / acceptance:** verify the exact C0 encoding and return it by revision;
add an MRC test that checks both size fields and unaffected PXA255 behavior.
This fixes identification, not the separate absence of a hardware data-cache model.

### PXA-010 — DPCSR is inaccessible

**Repair status (2026-10-28):** Fixed: DPCSR is mapped separately from DALGN, with the documented BrgSplit
reset and writable bit. `PxaDmaTest` checks both registers. Actual posted PIO
bridge timing remains outside this functional register fix.

**Priority: medium. Evidence: reproduced.** [`pxa_DMA.cpp:434`](../src/uarm/uarm/pxa_DMA.cpp#L434).

The probe reads `0x400000a4` and receives a failed memory access. The DMA decoder
tests offset `0x28` twice, so the second branch is unreachable; Intel places
DPCSR at offset `0xa4` (`0x29` in word units) and defines a reset `BrgSplit` bit.

**Repair / acceptance:** map the register, its reset value and writable/status
bits. Decide and document how posted transactions are represented; test both
DPCSR and adjacent DALGN without disturbing each other.

### PXA-011 — Enabling UART DMA aborts the emulator

**Repair status (2026-10-28):** The host abort is fixed. The three PXA270 UARTs
now assert independent receive and transmit DMA requests when enabled in FIFO
mode, honor FIFO thresholds and receive errors, and deassert or reroute requests
when configuration changes. DMA mappings also recognize a request asserted
before the mapping is installed. `PxaDmaTest` covers all three ports, receive
errors, threshold changes, trailing-byte requests and packed 32-bit reads.
RX transfers now preserve the peripheral's actual valid-byte count, latch and
clear EOR, and report end-of-chain with receive data remaining. TX DMA moves
FIFO bytes, and the receive timeout continues to run after the host client goes
idle. Tests cover one-to-three-byte tails, delayed DMA grants, the EOR descriptor
controls, end-of-chain, FIFO occupancy, and save/restore. Receive timeout now
accounts for the programmed baud divisor, data, parity and stop bits, rounding
four character times to the scheduler's 102.4 kHz batches; the zero-divisor
fallback retains the old four-batch behavior. The calculation assumes the nominal
PXA27x UART clock and does not follow clock changes, and serial byte delivery
still runs on the emulator's coarse schedule. Wider handshake and interrupt
conformance remains open.

**Priority: high. Evidence: reproduced.** [`pxa_UART.cpp:313`](../src/uarm/uarm/pxa_UART.cpp#L313).

Writing `0x80` to FFUART `IER` at `0x40100004` terminates the subprocess with
`pxaUART: DMA mode cannot be enabled`. Intel's UART chapter defines IER[7] as a
DMA request enable and separate RX/TX requests.

**Repair / acceptance:** model the UART DMA enable, FIFO threshold requests,
error behavior and deassertion through the proper DMA request mappings; test
all three PXA270 UARTs with FIFO enabled. Ordinary guest register writes must not
terminate the host.

### PXA-012 — SSP DMA requests use the wrong channel and ignore enables

**Repair status (2026-10-28):** RX and TX service now use their own mappings,
and requests respond to SSE, RSRE, TSRE and FIFO/control changes. Disabling
the port clears its FIFOs and requests. `PxaDmaTest` checks all three PXA270
ports, request assertion, deassertion and enable transitions. DMA now transfers
individual 8/16/32-bit FIFO samples and supports receive timeout, trailing-byte
requests, EOR, EOC and peripheral trailing-byte status. Tests exercise 16- and
24-bit loopback DMA and a timed trailing sample. SSTO currently advances at the
nominal 26 MHz peripheral bus rate in 102.4 kHz scheduler batches; clock changes,
sub-batch timing and additional serial modes remain open.

**Priority: high. Evidence: reproduced.** [`pxa_SSP.cpp:55`](../src/uarm/uarm/pxa_SSP.cpp#L55),
[`pxa_SSP.cpp:72`](../src/uarm/uarm/pxa_SSP.cpp#L72).

The transmit FIFO recalculation calls the **receive** DMA request offset. With
SSP1 RX mapped to channel 1, TX mapped to channel 2, and TX DMA enabled, the
probe sees request pending on channel 1 (`DCSR1=0x118`) and none on channel 2
(`DCSR2=0x8`). The request functions also do not gate on SSCR1 RSRE/TSRE or the
port's enable. Intel specifies independent RX and TX requests and enable bits.

**Repair / acceptance:** route each FIFO to its own request and gate it using the
specified control and FIFO state. Test request assertion/deassertion and channel
mapping for all three SSP ports with DMA and interrupt modes.

### PXA-013 — SSP drops the upper half of 17–32 bit words

**Repair status (2026-10-28):** SSP FIFOs, MMIO reads and client callbacks now
carry 32-bit values and use EDSS/DSS to mask the configured frame width. The
new snapshot layout preserves full FIFO entries and migrates version-zero
16-bit entries. `PxaDmaTest` covers 8, 16, 17 and 32 bits in loopback and
attached-client transfers, plus current and legacy FIFO snapshots. Additional
serial protocols, timing and DMA integration are not yet fully verified.

**Priority: high. Evidence: reproduced.** [`pxa_SSP.cpp:33`](../src/uarm/uarm/pxa_SSP.cpp#L33),
[`pxa_SSP.cpp:155`](../src/uarm/uarm/pxa_SSP.cpp#L155),
[`pxa_SSP.h:28`](../src/uarm/uarm/pxa_SSP.h#L28).

With EDSS=1, DSS=15 and 32-bit loopback, sending `0xdeadbeef` reads back
`0x0000beef`. The FIFOs and device callback are 16-bit and SSDR reads write only
16 bits to a 32-bit access buffer. Intel [SSCR0 and SSDR](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=482)
support words through 32 bits.

**Repair / acceptance:** implement 4–32 bit data width, full-width FIFO/MMIO
values and callback plumbing, masking/justification and saved-state migration.
Test 8, 16, 17 and 32 bits in loopback and with DMA and attached clients.

### PXA-014 — SSP overrun status clears backwards

**Repair status (2026-10-28):** Fixed: ROR is sticky, write-one-to-clear,
and drives the interrupt subject to SSCR0.RIM. `PxaDmaTest` fills the receive
FIFO, causes an overrun, and checks zero/one writes and the interrupt mask.

**Priority: medium. Evidence: reproduced.** [`pxa_SSP.cpp:146`](../src/uarm/uarm/pxa_SSP.cpp#L146).

Writing SSSR bit 7 sets ROR instead of clearing it; the probe sees bit 7 set
after a write of `0x80` without an overrun. Intel [Table 8-11](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=499)
defines ROR as write-one-to-clear.

**Repair / acceptance:** clear only the requested status bits, preserve other
flags, and recalculate interrupt state. Test a real FIFO overrun, writes of zero
and one, and its interrupt mask.

### PXA-015 — I2S transmit threshold is off by one

**Repair status (2026-10-28):** The TX threshold now includes TFTH itself,
service requests track controller enable and control writes, and interrupt
mask/clear writes update the interrupt immediately. `PxaDmaTest` checks the
boundary, RX/TX requests, controller enable and interrupt masking. Clean
shutdown now drains transmit data, pads and requests trailing receive data,
blocks writes until completion, and survives snapshots; the receive-not-empty
status polarity was also corrected. Audio-clock and missing-bit-clock timeout
timing remain approximations.

**Priority: medium. Evidence: reproduced.** [`pxa_I2S.cpp:45`](../src/uarm/uarm/pxa_I2S.cpp#L45).

With `TFTH=1`, I2S enabled and one word in the TX FIFO, SASR0 TFS is clear. Intel
[SACR0](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=723)
requires service while the count is less than `TFTH + 1`. The implementation uses
`count < TFTH`. Register writes also need to recalculate service/interrupt state.

**Repair / acceptance:** apply the correct threshold and update service on FIFO
and control changes. Test boundary counts, both DMA requests and interrupt masks.

### PXA-016 — PXA270 timer 0–3 uses the PXA255 clock

**Repair status (2026-10-28):** PXA270 timers now use 3.25 MHz while PXA255
keeps 3.6864 MHz. Scheduler deadlines retain the fractional nanoseconds of
both frequencies; CPU-cycle conversion now also preserves sub-nanosecond
remainder across calls, frequency changes and snapshots. Legacy timer fractions
and scheduler state are migrated on load. `Scheduler` checks elapsed time and
both saved fractions; `PxaDmaTest` checks the 1 MHz derived counter.
Sleep/wakeup and full clock-domain behavior still need integration validation.

**Priority: high. Evidence: source-confirmed.** [`soc_PXA.cpp:688`](../src/uarm/uarm/soc_PXA.cpp#L688),
[`pxa_TIMR.cpp:19`](../src/uarm/uarm/pxa_TIMR.cpp#L19).

The scheduler and extended-timer scaling assume 3.6864 MHz for every SoC. Intel
[§22.4.3–22.4.5](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=965)
specifies 3.25 MHz for PXA27x and 3.6864 MHz for PXA25x. Nominally the PXA270
counter therefore advances about 13.43% too fast; integer scheduler period
rounding also needs consideration.

**Repair / acceptance:** select the rate by processor revision, keep fractional
scheduler precision, update extended-clock scaling and account for old saved
states. Test elapsed emulated time, OS timer interrupts, 32 kHz and 1 MHz
channels, sleep/wakeup, and PXA255 regression.

### PXA-017 — Extended timer compare and count modes are incorrect

**Repair status (2026-10-28):** Counter writes now start the appropriate
channels, shared matches use OSCR4 or OSCR8, one-shot counters stop, and
periodic reset handles multiple matches in a batch. Match/counter writes update
status immediately, OSNR captures reads in snapshot mode, and wake estimates
account for shared-counter resets. Timer chunks preserve running and snapshot
state. External clock and synchronization GPIO edges now reach the selected
channels; synchronization takes effect on the next selected clock and survives
a snapshot. SSP transfers also clock channels configured for the corresponding
SSP frame source. Channels 10 and 11 now drive CHOUT0 and CHOUT1 through their
configured GPIO alternate functions, with output state saved. `PxaDmaTest`
checks these cases and compares batched with single-tick execution for all P/R
combinations. SSP frame timing is still an approximation (one event per modeled
transfer), UDC frame events are not connected, and low-power clock-domain
behavior remains open.

**Priority: high. Evidence: reproduced.** [`pxa_TIMR.cpp:43`](../src/uarm/uarm/pxa_TIMR.cpp#L43),
[`pxa_TIMR.cpp:114`](../src/uarm/uarm/pxa_TIMR.cpp#L114),
[`pxa_TIMR.cpp:183`](../src/uarm/uarm/pxa_TIMR.cpp#L183).

- Writing OSCR0 equal to an enabled OSMR0 leaves OSSR clear; Intel §22.5.7 says a
  counter or match write equal to its counterpart sets the status immediately.
- Channel 4 in one-shot mode continues to count past a match: after match 5, the
  probe sees OSCR4=10 rather than stopping at 5.
- With channel 10's C bit clear, it should compare against OSCR8. At OSCR8=5 and
  OSMR10=5, OSSR bit 10 remains clear because the implementation selects OSCR10.
- A periodic reset at match 5 with 27 derived increments batched in one call gives
  OSCR4=22 instead of 2. Repeated matches in a batch are not handled.

Intel [§22.4.2 and OMCR tables](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=965)
define the shared counters, one-shot and periodic modes. Snapshot register OSNR,
external/frame clock sources, synchronization and channel outputs are also not
modeled and should be tracked as feature gaps.

**Repair / acceptance:** fix immediate comparison, counter ownership/start/stop,
periodic multi-match batching and saved fractional state; test channels 4–11,
C/P/R combinations, wraparound, multiple matches, external clocks and snapshot.
Ensure batched and one-tick execution produce equivalent results.

### PXA-018 — Watchdog match terminates the host instead of resetting the guest

**Repair status (2026-10-28):** The watchdog now requests a guest reset without
aborting the host, including when timer interrupt 3 is masked. Reset is deferred
until the current scheduler callback finishes; RCSR retains previous causes and
records watchdog/sleep-exit status. `PxaDmaTest` checks single and batched matches
including wraparound, and `Scheduler` checks that other callbacks are not run
before the deferred reset. A synthetic Zire 72 SoC test also covers the complete
reset path and exposed a separate null-NAND reset crash, now fixed. The PXA270
RTC trim register and its lock are retained across watchdog reset, as required
by the manual's reset table. The existing SoC reset uses a power-on snapshot;
remaining reset-class and retained-state behavior still needs verification.

**Priority: high. Evidence: reproduced.** [`pxa_TIMR.cpp:80`](../src/uarm/uarm/pxa_TIMR.cpp#L80).

Enable OWER.WME and match OSMR3: the isolated timer subprocess aborts with
`WDT fires`. Intel [§2.7 and §22.5.3](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=976)
specifies a watchdog reset of the processor/peripherals, with particular reset
and retained-state behavior.

**Repair / acceptance:** route the watchdog into the SoC reset mechanism, model
reset cause/retention and keep the host alive; test single and batched ticks,
interrupt masking and the other PXA reset types.

### PXA-019 — Wireless MMX state is absent from saved and injected CPU state

**Repair status (2026-10-28):** All Wireless MMX data and control registers now
use a versioned chunk in the CPU save/load path, including injected calls. Old
snapshots without the chunk initialize the coprocessor to reset state.
`Pxa270CpuTest.WirelessMmxSurvivesSnapshotsAndInjectedCalls` checks same-instance,
fresh-instance, injected-call and old-format round trips through guest instructions.

**Priority: high. Evidence: reproduced for CPU save/load; SoC omission source-confirmed.**
[`soc_PXA.cpp:603`](../src/uarm/uarm/soc_PXA.cpp#L603),
[`soc_PXA.cpp:653`](../src/uarm/uarm/soc_PXA.cpp#L653),
[`pxa270_WMMX.cpp`](../src/uarm/uarm/pxa270_WMMX.cpp).

Save with `wr0=0x8000000000000031`, overwrite it with `0x1234`, and load: it
remains `0x1234`. The PXA270 coprocessor is not serialized by the SoC; the CPU
register save does not include it. This can corrupt a resumed guest or a guest
interrupted by an injected operation.

**Repair / acceptance:** save/restore all Wireless MMX data/control/flag registers
in every relevant state path; test fresh-instance and same-instance restore,
injected calls and backward compatibility with existing snapshots.

### PXA-020 — PXA270 peripheral and power-manager state is missing from snapshots

**Repair status (2026-10-28):** The PXA270-only power registers are now stored
in a versioned power-manager chunk. Version-zero snapshots load with reset
defaults for registers they did not contain. `Pxa270StateTest` checks those
registers and legacy loading. Keypad, IMC, the currently implemented USB
registers, and camera/sensor state now have independent chunks, with defaults
for old sessions. Keypad and camera interrupt/DMA lines are recalculated on
load; an active camera frame is preserved even on a fresh instance. Tests cover
registers, keypad input/IRQ, old-chunk defaults and active/fallback camera
frames. A constructed PXA255 SoC also round-trips its original power and PWM
state. Camera images supplied by the host remain external input for subsequent
frames; full active-I/O integration remains open.

**Priority: high. Evidence: reproduced for PSTR; other omissions source-confirmed.**
[`soc_PXA.cpp:569`](../src/uarm/uarm/soc_PXA.cpp#L569),
[`soc_PXA.cpp:619`](../src/uarm/uarm/soc_PXA.cpp#L619),
[`pxa_PwrClk.cpp:30`](../src/uarm/uarm/pxa_PwrClk.cpp#L30).

PXA270 keypad, internal-memory controller, USB client and camera state are not
saved by `SocPXA`. The power manager serializer omits PXA270-only PSTR, PVCR,
PUCR, PKWR, PKSR and PCMD. Probe: save PSTR=`0x100`, change it to 0, load; it
stays 0. PXA270 SRAM itself is allocated in the shared memory buffer; its memory
serialization must be checked separately rather than assumed missing.

**Repair / acceptance:** define versioned chunks and load defaults for old files,
restore device state and recompute derived IRQ/DMA/scheduling state. Exercise
active camera, keypad, power and USB states where supported, both fresh and
existing instances, including a PXA255 snapshot regression.

### PXA-021 — Every PWM instance loads PWM0's saved state

**Repair status (2026-10-28):** Fixed: each PWM loads its own existing chunk.
`Pxa270StateTest` checks control, duty and period on four distinct channels;
the chunk layout itself is unchanged, so historical snapshots use the same
corrected index selection.

**Priority: high. Evidence: reproduced.** [`pxa_PWM.cpp:94`](../src/uarm/uarm/pxa_PWM.cpp#L94).

Save PWM0 control `0x11` and PWM1 control `0x22`, then restore: PWM1 reads `0x11`.
Saving uses `ChunkType::pxaPwm + index`, but loading ignores the index. This also
affects PWM2 and PWM3 on PXA270.

**Repair / acceptance:** select the matching chunk on load; round-trip four
different PWM states, including historical snapshots.

### PXA-022 — Writing keypad wake status clears the wake enable register

**Repair status (2026-10-28):** The register corruption is fixed: writes to
PKSR now clear PKSR without changing PKWR. Enabled high keyboard-input GPIOs
now wake the sleeping SoC and latch their corresponding PKSR bits, including
inputs already high on entry to sleep. `Pxa270SocTest` checks pin mapping,
direction and alternate-function gating, immediate wake, status clearing and
snapshot restore. The matrix-key model now drives configured keypad input pins
when an enabled, configured scan output is active. An assembled Palm TX test
checks a matrix key, its PKSR status and the inactive-column case. The
sleep-exit reset is now modeled as described under PXA-030; GPIO hold behavior
and the remaining power domains still require validation.

PXA270 GPIO wake sources now honor PWER and rising/falling-edge selection,
including both multiplexed input groups, and latch PEDR. An assembled Zire 72
test previously assumed its power key was connected directly to GPIO0. Device
testing exposed that assumption as wrong; both Palm boards use the keypad matrix
(PXA-032). RTC wake also latches PEDR. These wake paths now use the mode-specific
behavior in PXA-030.

**Priority: medium. Evidence: reproduced.** [`pxa_PwrClk.cpp:295`](../src/uarm/uarm/pxa_PwrClk.cpp#L295).

Write PKWR=1, then write 1 to PKSR: PKWR becomes 0. The PKSR write-one-to-clear
case mistakenly modifies `PKWR`; PKSR itself is not cleared. The model also lacks
complete keypad wake-event behavior, so this test establishes register corruption,
not an end-to-end wake failure.

**Repair / acceptance:** clear PKSR only, model wake-event latching and masking,
and test enable/status independently across sleep, wake and snapshot.

### PXA-023 — RTC counter writes and PXA270 extended functions are missing

**Repair status (2026-10-28):** RCNR writes now establish a guest counter
offset while retaining the existing host Palm-epoch time source. Alarm crossing
handles counter wrap and backwards host-clock changes, and the offset is
versioned in saved state; older snapshots retain the original host-time policy.
The PXA270 periodic and stopwatch counters now run at 1 kHz and 100 Hz,
respectively, with their enable, alarm, write-one-to-clear, wake and snapshot
behavior. The calendar implements paired day/year writes, leap-day rollover,
date and weekday alarm matching, and saved pending writes. `PxaDmaTest`
exercises these paths, and `Pxa270SocTest` checks RTC wake with the interrupt
disabled. The trim divider and delete count now affect the 1 Hz clock, including
divider-zero stopping, fractional carry, locking and snapshot restore; the
watchdog preserves trim and resets the counter. The host clock is sampled at
one-second granularity, so individual oscillator edges and trim-delete timing
are approximated. Stopwatch and periodic counters follow emulated time rather
than continuing during a suspended emulator session. Calendar rollover, trim
and alarm semantics still need wider conformance testing.

**Priority: medium. Evidence: reproduced for RCNR; remaining scope source-confirmed.**
[`pxa_RTC.cpp:74`](../src/uarm/uarm/pxa_RTC.cpp#L74).

Writing RCNR=`0x12345678` is ignored and the subsequent read returns host Palm
epoch time. Intel defines RCNR as read/write. RTC trim is stored but ignored,
RTSR is only eight bits, and the PXA270 calendar, stopwatch and periodic alarm
registers are not implemented. The host-time mapping is an existing product
integration choice and needs explicit compatibility handling.

**Repair / acceptance:** preserve a guest-writable offset/counter relative to the
chosen host or virtual clock, implement required alarms/extended registers and
trim semantics, and version the saved state. Test counter writes, rollover, alarm
crossing, clock changes, suspend/resume and old sessions.

### PXA-024 — PXA270 USB client FIFO is a host-aborting stub

**Repair status (2026-10-28):** Endpoint FIFO reads and writes now return a
guest bus fault instead of terminating the host. `PxaDmaTest` checks both
directions and verifies other UDC registers remain accessible. USB endpoint
transport, FIFO contents, DMA and enumeration remain explicitly unsupported;
the bus-fault policy is a compatibility fallback, not hardware emulation.

**Priority: medium, feature gap. Evidence: reproduced.**
[`pxa270_UDC.cpp:61`](../src/uarm/uarm/pxa270_UDC.cpp#L61).

A word read of endpoint 0 FIFO at `0x40600300` aborts the subprocess. The device
has register storage but no functional endpoint transport/DMA/interrupt model.
Whether USB host connectivity is a product requirement is separate from the
processor accuracy finding.

**Repair / acceptance:** either implement the specified endpoint/FIFO, interrupt,
DMA and host transport behavior, or explicitly expose this as unsupported without
terminating the host. Test enumeration and packet transfers if implemented.

### PXA-025 — XScale performance monitor is not implemented

**Repair status (2026-10-28):** The XSC2 CP14 PMNC, CCNT, INTEN, FLAG,
EVTSEL and PMN0–PMN3 registers now support enable/reset, divider, overflow,
interrupt and saved-state behavior. Event `0x07` counts interpreted ARM/Thumb
instructions; CCNT advances in the emulator's instruction-based cycle units.
`Pxa270CpuTest` executes the Intel CP14 encodings and checks overflow, masking,
division and state restoration. This is an approximation: real XScale core
cycles, PACE execution, and the cache, TLB, branch and pipeline events are not
modeled. Unimplemented events remain inactive and cannot be used for hardware
performance measurements.

**Priority: medium, feature gap. Evidence: source-confirmed.**
[`pxa_PwrClk.cpp:62`](../src/uarm/uarm/pxa_PwrClk.cpp#L62).

The CP14 handler accepts only CRm=0 and implements clock/power/debug stubs. Intel
PXA27x §2.2.2 assigns PMNC, CCNT, interrupt/overflow controls and four event
counters to CRm=1/2. Software using those registers cannot observe the documented
PMU.

**Repair / acceptance:** decide a functional and timing scope, implement control,
counters and overflow/interrupts for supported events, or document an explicit
compatibility policy. Add CP14 guest tests using the PXA270 encodings.

### PXA-026 — Several PXA270 peripheral blocks are absent

**Repair status (2026-10-28):** These blocks remain explicitly unsupported for
the current Palm TX/Zire 72 models. Their MMIO regions are left unmapped, so a
guest access fails as a bus access rather than returning fabricated register
values or terminating the host. `Pxa270SocTest` checks all five regions on a
constructed PXA270 SoC. The repository's board wiring does not establish
whether the physical devices use these interfaces; implementing a required block
still needs its board wiring and a functional peripheral model.

**Priority: medium, feature gap. Evidence: source-confirmed.**
[`soc_PXA.cpp:150`](../src/uarm/uarm/soc_PXA.cpp#L150).

The PXA270 constructor does not register models for the fast infrared port,
Mobile Scalable Link, USIM, Memory Stick, or USB host controller. Intel's
[peripheral map](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=1158)
assigns the first four regions at `0x40800000`, `0x41400000`, `0x41600000`, and
`0x41800000`; the USB host is in the `0x4c000000` region. The presence of DMA
request and interrupt constants alone does not implement those devices. This is
a processor coverage gap; whether any of those blocks is wired or needed on the
specific Palm boards still needs confirmation.

**Repair / acceptance:** determine the supported product scope per block. For any
required block, implement its MMIO register set, reset values, transfer, interrupt,
DMA and snapshot behavior and test it with the relevant board wiring. For excluded
blocks, document their unsupported status and define a predictable guest-facing
policy.

### PXA-027 — Constructing a SoC with an empty NAND image crashes

**Repair status (2026-10-28):** Fixed. The NAND constructor now allocates its
blank image before filling it with erased bytes. `Pxa270SocTest` exercises the
direct PXA255 SoC constructor with no supplied NAND and checks both ends of the
created image. The web wrapper previously masked this bug by supplying its own
blank image; the same constructor is used by NAND-backed PXA270 models.

**Priority: high. Evidence: reproduced while adding reset and snapshot integration
tests.** [`nand.cpp`](../src/uarm/uarm/nand.cpp) filled a null pointer before the
allocation. The correction makes the intended blank-image path usable.

### PXA-028 — Reserved GPIO bits can index beyond the physical pin array

**Repair status (2026-10-28):** The GPIO change-notification loop now ignores
bits outside the processor's physical pin count and uses unsigned shifts.
`Pxa270SocTest` writes the reserved bits of GPIO bank 3 under address and
undefined-behavior sanitizers. GAFR3_U is now decoded at its documented
address; writing the adjacent reserved address no longer indexes beyond the
alternate-function array.

**Priority: high. Evidence: source-confirmed while implementing GPIO wake.**
The last GPIO bank has only 25 physical pins on PXA270, but writes to its
direction and output registers could cause a notification lookup at pin 121 or
above. The notification array ends at pin 120, and the signed shift for bit 31
has also been replaced with an unsigned operation. Ignore reserved pin bits in
the notification path. A separate off-by-one register case made the GAFR3_U
write inaccessible and caused writes to the next, reserved address to access a
nonexistent array element.

### PXA-029 — Keypad manual scan and software-triggered scan use wrong bits

**Repair status (2026-10-28):** Manual scanning now selects columns using
KPC.MS0–MS7, and writing KPC.AS starts an automatic scan and clears AS when
complete. `PxaDmaTest` checks two independently selected columns and a
software-triggered scan against the keypad result registers.

**Priority: medium. Evidence: source-confirmed while tracing matrix wake.**
The manual scan read KPC.ME as column zero's select bit and shifted the other
column selectors by one. The software-scan trigger tested reserved bit 31
instead of AS at bit 30. See Intel PXA27x manual §18.5.1.

### PXA-030 — PXA270 power-mode encodings and sleep exit are conflated

**Repair status (2026-10-28):** The PXA27x PWRMODE mode field is now
decoded independently of its voltage-change bit. Standby, sleep and deep-sleep
stop ordinary peripheral work and require power-manager wake sources, while idle
continues to use interrupt wake. Sleep exit queues a reset and retains the
specified power and RTC state. Focused entry, wake, reset, retention and snapshot
tests have been added; further clock, voltage and power-domain behavior remains
open.

The implementation now distinguishes idle, standby, sleep and deep-sleep, and
decodes the mode even when the voltage-change bit is set. The voltage-change
sequencer itself is not implemented. Standby retains the CPU, stops
normal peripheral scheduling and resumes at the following instruction; a powered-
off PI domain is reset on exit. Sleep/deep-sleep wake queues a full SoC reset,
preserving the RTC, the documented power-manager registers, and the selected PI
and SRAM state. Powered-off SRAM is represented by zeroes. RTC, GPIO/keypad and
active-PI timer/I2C wake sources are gated separately from ordinary interrupts.
The power-mode and pending-reset state is versioned for snapshot compatibility.
`Pxa270SocTest` exercises standby clock gating, active-PI wake with the interrupt
controller masked, retained/powered-off domains, snapshots before and after a
sleep wake, the software status bits, keypad wake from sleep, and the restriction
on keypad wake from deep-sleep. A held keypad input is also ignored when a
different GPIO changes during deep-sleep; an enabled GPIO wake still works.
The complete pin hold/output states, all wake sources, power-fault
sequences, oscillator/voltage transitions and their delays remain open; retained
peripheral reset behavior needs broader hardware validation.

**Priority: high. Evidence: source-confirmed.** Intel PXA27x manual tables
3-37 and 3-2 distinguish idle (`M=1`), standby (`M=2`), sleep (`M=3`) and
deep-sleep (`M=7`); bit 3 requests a voltage change. The previous implementation
treated `8` as deep idle, ignored standby/deep-sleep, and immediately reset the
CPU on sleep entry without waiting for a wake source or retaining the specified
registers.

**Repair / acceptance:** implement mode-specific entry, allowed wake sources,
clock gating, sleep-exit reset classes and retention; exercise old and new
snapshots and actual Palm device sessions. Verify power-domain and oscillator
transitions against the hardware reference.

### PXA-031 — DMA compare descriptors are treated as data transfers

**Repair status (2026-10-28):** Compare descriptors now read the source and
either a target word or an unmodified immediate value, set/clear DCSR.CMPST,
and follow DDADR.BREN using the resulting status. Descriptor LEN is ignored
for the comparison and bus faults stop the channel. Processing of empty and
compare-only descriptor chains is bounded per scheduler invocation. Tests cover
equal and unequal branches, immediate low bits, memory-to-memory comparisons
and invalid addresses.

**Priority: high. Evidence: source-confirmed.** Intel PXA27x manual §5.4.2.1
and table 5-15 specify compare and conditional branch descriptors. The previous
model either skipped a zero-length compare or copied bytes for a nonzero LEN,
and aligned away the low bits of an immediate comparison value.

**Remaining:** verify descriptor-completion interrupt details and unusual
branch/compare combinations against hardware or an independent model.

### PXA-032 — Palm power-key wiring used the wrong input

**Repair status (2026-10-28):** Real-ROM power-button testing showed that
the emulated Zire 72 activated Voice Memo rather than switching off. The
emulator drove GPIO0 for both devices and connected only the TX to the keypad
matrix. The [Linux Zire 72 board definition](https://android.googlesource.com/kernel/msm/+/a8e026c785b3fecef0ef5c00c15223542c4db8f5/arch/arm/mach-pxa/palmz72.c)
and [Palm TX board definition](https://android.googlesource.com/kernel/tegra/+/4bde23f8751f388867766b0a62ed1ef8b7e01561/arch/arm/mach-pxa/palmtx.c)
both describe the power key as keypad row 0, column 0. GPIO0 on the Zire is
power detection, not the button. Both device models now use the keypad matrix;
the GPIO0 key mapping has been removed. Both real ROMs passed power-off, wake,
and application launch, including wake from a snapshot taken while off, both
after a guest reset and from the supplied older sessions.

The supplied sessions predate keypad-state serialization and contain no saved
keypad configuration. When such a session is loaded on either Palm board and
all seven saved GPIO directions and alternate functions match the stock matrix,
the emulator reconstructs the common four-row, three-column automatic scan
configuration. This is a documented compatibility inference; an old snapshot
cannot recover any other keypad settings it never stored. Snapshots with a
keypad chunk retain their saved configuration rather than using the inference.

### PXA-033 — Palm OS sleep was deliberately intercepted

**Repair status (2026-10-28):** The real-ROM power test also reached an
existing `SysSleep` patch that returned without invoking the guest sleep path.
The patch and a related auto-off override were enabled for all PXA devices.
They are now disabled for PXA270; the existing policy remains for older devices.
Palm TX and Zire 72 both passed power-off, wake, application launch and
sleeping-session restore, with and without a guest reset. Sleep exit also preserves emulator
metadata for the resumed Palm OS process, including PACE state and pending patch
callbacks. The unsupported power-domain and wake cases listed under PXA-030
remain open.

### PXA-034 — MMU transition discarded already-fetched instructions

**Repair status (2026-10-28):** The XScale now retains the sequential ARM
instructions fetched from the current 32-byte line when CP15 changes the MMU
enable bit. A branch discards the remaining buffered instructions. The buffer
is versioned in CPU snapshots and checked on load. A regression maps different
instructions at the same virtual address before and after enabling the MMU,
checks the transition and branch, and repeats it after save/restore. The Intel
[XScale core manual](https://www.cin.ufpe.br/~ensb/courses/public_html/slides/xscale-user-guide.pdf#page=42)
specifies that MMU enable takes effect sometime between the control-register
write and the instruction following CPWAIT, and recommends an identity mapping
over that sequence. It does not specify this emulator's exact 32-byte buffering
rule: that rule is a functional approximation chosen to support the observed
Palm wake code and still needs independent hardware validation.

**Priority: high. Evidence: reproduced with both Palm ROMs.** Their wake code
enables the MMU and expects the following instructions to complete before
branching to the restored virtual address. The previous model fetched
the second following instruction from the new mapping and executed zero-filled
memory until a guest exception. Buffered instructions are now kept separately
from ordinary cache hits, so the permission checks added for warm cache lines
continue to apply to new fetches. CPWAIT effects and pipeline/cache timing,
including the extent of already-fetched instructions, remain approximate.

### PXA-035 — MMC DMA request remains asserted when DMA is disabled

**Priority: high. Evidence: reproduced.** With the MMC receive or transmit
request asserted, clearing MMC_CMDAT.DMA_EN left the corresponding DMA request
pending. The [Intel PXA27x manual, table 15-11](https://support.eurotech-inc.com/developers/datasheets/PXA270_DeveloperManual.pdf#page=764),
defines DMA_EN as selecting DMA versus programmed-I/O FIFO access, and says it
masks the FIFO service interrupts in DMA mode. A request retained in
programmed-I/O mode contradicts that selection.

**Repair status (2026-10-28):** The MMC now recomputes both request lines when
DMA is enabled or disabled, and when loading a saved state. The regression
checks receive and transmit independently and reloads a snapshot with a stale
request from the older behavior. MMC FIFO thresholds, actual data transport,
timing and other DMA combinations remain to be validated.

### PXA-036 — Zire 72 WebAssembly post-wake probe is interrupted

**Priority: high. Evidence: reproduced.** In two
optimized WebAssembly runs, the Zire 72 display woke and the probe's initial
sound/MIDI measurements completed, but its scheduled-alarm and touch records
were still empty when exported. A native run using the same session and a
power cycle completed the scheduled alarm and all six touch gestures. The same
optimized WebAssembly test passed without the power cycle. A later frame capture
showed Voice Memo recording in the foreground before the test sent its touch, so
the probe was no longer the active application.

**Repair status (2026-10-28):** After fixing the held-key loss described in
PXA-038, the same optimized WebAssembly Zire 72 power-cycle test completed its
sound, scheduled-alarm, MIDI and touch checks. That before/after result connects
the failure to the key-reset fix, although the exact guest path into Voice Memo
was not independently traced. The WebAssembly test uses a Node browser-like
environment; a full browser runtime test remains open.

### PXA-037 — SD insertion exposes a stalled native sound driver in a saved Zire session

**Priority: high. Evidence: reproduced; Zire blocking call isolated and reset
recovery verified; origin of the saved driver state remains open.** The original
investigation follows; see the recovery and VFS results below for the latest
status. In native
tests using the supplied initialized Palm TX and Zire 72 sessions and copies of
existing SD images, the emulator accepted insertion but could not prepare the
injected syscall to launch Card Info, even after automation reported ready.
Six launch attempts spaced ten seconds apart also failed on each device.
Both failures also occur in an isolated comparison build using the preceding MMC
implementation, so they were not introduced by PXA-035 alone.
Using the same newly saved Zire launcher session, the manual card screen also
failed to open in a comparison build with the repository's original DMA and
MMC implementations. Because it used the rest of the repaired core, that
comparison alone did not distinguish a repair regression from an older problem. A subsequent **full build of the pre-audit revision**
`f51dd9a70abe21bf26132ad46ea082a393d044f0`, using the original initialized
Zire session and the same copied SD image, reproduced the UI failure. Card Info
opened before insertion; after insertion, both short taps and longer stationary
strokes left the launcher visible. Ejecting the card did not restore application
launch in that run. The repaired build repeated the same sequence. This
establishes that this Zire UI symptom predates the audit repairs; it does not
establish the cause or baseline behavior of the separate TX injection failure.
With the cards supplied at startup, the Zire again could not prepare the Card
Info launch, while the TX did not become automation-ready before the timeout.
An instrumented Zire run proceeded past SDIO detection and issued repeated
single-block reads, but that trace alone does not show that the guest mounted
the filesystem or reached its application event loop.
After that activity, one CPU/register sample found the guest in its idle loop,
with zero MMC blocks remaining, both mapped MMC DMA channels stopped and no
pending interrupt at the sampled instant. This is a snapshot, not proof that
the earlier DMA or interrupt sequence was correct.
In a separate manual UI check, the TX opened Card Info and displayed the
inserted card's capacity and application directory. On the Zire, the previous
application stayed visible and did not respond to the tested Home and Files
taps after insertion. The same behavior occurred from a clean launcher: after
insertion, tapping Card Info left the launcher unchanged. These checks narrow
the failure but do not establish its cause or validate all SD operations.
An instrumented run showed the post-insertion pen-down and pen-up events reach
the emulated WM9712 codec, and the guest changed codec pen-interrupt settings
during the contact. The later Palm OS event and application-launch path has not
been traced.
This does not establish whether card initialization, guest execution, the
injected-call readiness check, the selected images, or another component is
responsible. Compare with a known-good baseline, trace the Zire card command/DMA
sequence and guest execution, and verify reads and writes from the guest before
marking SD support as working.


**SD image/specification check (2026-10-28):** The supplied failing image is
33,554,432 bytes (32 MiB), containing a FAT16 boot sector directly at sector
zero rather than an MBR. It has 512-byte sectors, four sectors per cluster,
one reserved sector, two 64-sector FATs, 512 root entries and 65,536 total
sectors. Its media byte is `0xf0` (floppy) rather than the SD file-system
specification's `0xf8`; the boot-sector label `TCPMPTEST` has no corresponding
root-directory volume label. The read-only `fstools fsck` reports that label
inconsistency, not lost clusters or broken file chains. The original image
was not changed. A private copy with matching label and `0xf8` in both the
BPB and FAT headers passes fsck.

The emulator's `vsdReset` treats this capacity as standard-capacity SD, not
SDHC. Thus a 32 MiB FAT16 image does not present the FAT32/exFAT or SDHC
compatibility problem associated with modern high-capacity cards. The Zire
manual confirms SD/SDIO/MMC support but does not state the exact capacity
limit. The original image's absent MBR and nonstandard media marker justify
controlled layout comparisons; neither the `.img` filename nor a host-side
filesystem check alone proves acceptance by the Palm driver.


Controlled format comparisons also reproduced the failure with freshly created,
fsck-clean MBR images: the repository formatter's 32 MB FAT12 and 128 MB FAT16
images, a 32 MiB FAT12 volume with SD-recommended 16 KiB clusters and its
partition starting at sector 51, and a 32 MiB FAT16 volume with 2 KiB clusters
starting at sector 63. Both latter partitions used type `0x04`, 512-byte sectors,
two FATs, matching root/boot labels and media byte `0xf8`. The corrected private
copy of the original superfloppy also failed. Card Info was opened before
insertion in these runs and retained its “No Card Inserted” display afterward.
These tests narrow the cause; filesystem consistency is not equivalent to full
SD-format conformance or proof of physical-Zire compatibility.

An isolated comparison changed standard-capacity CSD.FILE_FORMAT from `0`
(partitioned disk) to `1` (FAT boot sector without a partition table), matching
the corrected superfloppy's actual layout. That comparison still failed. No
product change was made from this experiment. The current model's fixed format
metadata merits separate validation, but changing that flag alone does not
repair the observed mount failure.

In contrast, a completely zeroed 32 MiB card produced the expected
“Unrecognized Format” dialog offering to format the external device. This is a
useful distinction: the guest detects the card and reaches its unsupported-format
UI path. It directs further investigation toward mounting a recognized FAT
volume and the resulting notifications, rather than a universal loss of card
insertion or pen input.

Accepting the format dialog caused the actual Zire ROM to write an MBR with
one type-`0x04` partition at sector 32 (65,504 sectors) and a FAT16 volume with
OEM string `PALM 4.0`, media byte `0xf8`, 2 KiB clusters, two 64-sector FATs and
512 root entries. The exported result passes fsck. Card Info still displayed
“No Card Inserted” after formatting, and reinserting that guest-formatted image
in a fresh emulator session reproduced the failure. This directly establishes
that FAT16 at this capacity is chosen by the supplied Zire ROM's own formatter;
it strongly argues against the proposed unsupported-filesystem explanation.
The format run also logged CMD55 and CMD6 rejected while the virtual card was
in identification state. Their causal role has not been established; trace the
full command/state sequence rather than relaxing the state checks speculatively.

| Controlled image / metadata | Filesystem check | Native Zire result |
| --- | --- | --- |
| Original 32 MiB FAT16 superfloppy | Volume-label mismatch; no broken chains reported | Previously reproduced UI failure |
| Original copy with `0xf8` media headers and consistent label | Clean | Card Info stayed at “No Card Inserted” |
| Fresh repository-formatted MBR / FAT12 (32 MB option) | Clean | Same failure |
| Fresh repository-formatted MBR / FAT16 (128 MB option) | Clean | Same failure |
| Fresh 32 MiB MBR / FAT12, 16 KiB clusters, partition at sector 51 | Clean | Same failure |
| Fresh 32 MiB MBR / FAT16, 2 KiB clusters, partition at sector 63 | Clean | Same failure |
| Corrected superfloppy with isolated CSD.FILE_FORMAT=`1` comparison | Clean | Same failure |
| Zero-filled 32 MiB card | Intentionally unformatted | Expected format prompt appeared |
| FAT16 written by the supplied Zire ROM, partition at sector 32 | Clean | Failure after formatting and after fresh-session reinsertion |

The original ROM sessions and SD image were preserved. Logs, exported test-card
copies and visually inspected screenshots are under the private temporary
`/tmp/pxa270-sd-format/` directory. No emulator behavior was changed for these
format experiments. A focused protocol regression independently decodes CSD
capacity, checks OCR.CCS=0 without host HCS, and verifies byte-addressed reads
for the failing 32 MiB size, a formatter-produced larger size and the SDSC
capacity boundary. These protocol checks do not validate the Palm VFS mount
or certify physical-Zire compatibility. With this regression, the full uARM
suite passed **140 tests in 14 suites** under AddressSanitizer and
UndefinedBehaviorSanitizer.

**Native sound isolation and recovery (2026-10-28):** Tracing native calls on
the failing launcher session shows card initialization and FAT/root reads
complete. The expansion notification then calls `SndPlayResource` with the
insertion WAV, `sndSystemVolume` (`-1`) and `sndFlagSync` (`0`). The path opens
the sound HAL and enters `HALSoundWrite`, then waits indefinitely on an audio
buffer semaphore. Background kernel/timer activity continues while the
foreground application and mount notification remain blocked. This reproduces
with host audio both enabled and disabled. It bypasses the existing
`SndPlaySystemSound` compatibility hook.

An isolated diagnostic hook that returns success from `SndPlayResource`
immediately lets that same saved session mount the same card: Card Info
displays 31.9 MB and responds to input. **That silent bypass was not retained.**
Palm's [Sound Manager reference](https://palm.wiki/development/docs/601/PalmOSReference/SoundManager.html)
specifies actual waveform playback, volume scaling (1024 is unity gain), and
different synchronous/asynchronous return behavior. Skipping the call would
hide the stalled driver and violate that API.

The failed session begins with DMA channel 0 reporting `RUN|STOPSTATE` but
zero descriptor/source/target/command registers. Its mount-time sound setup
submits a final 4096-byte silence descriptor with no end interrupt enabled;
the channel stops and the sound task never progresses to the normal
interrupt-driven ping-pong buffers. A freshly initialized working session has
the driver's regular interrupt-enabled buffers. Clearing the unusual initial
RUN bit on snapshot load did not repair the failure. No speculative DMA
normalization was retained; the PXA manual permits important differences
between setting RUN before and after writing a descriptor.

Disabling PACE and resetting initially produced a working comparison, but
that changed guest initialization too. The decisive control uses the
**unmodified production emulator**, a copy of the failing launcher session,
the normal `reset` command, and completion of the ROM's setup screens.
It mounts the guest-formatted card, opens Card Info through an injected
application launch, and remains responsive. A saved copy of that recovered
session also mounts the **original FAT16 superfloppy**, with host audio enabled.
This supports recovery by reinitializing guest audio, consistent with the
older stopped-driver warning in `doc/palm-tx-audio.md`. It does not establish
which earlier instruction or peripheral event originally damaged the saved
driver, nor prove that PACE has no other defects. The reset control was
performed only on disposable copies; the original session and card remain
unchanged. Because setup reappeared, do not describe this as a proven
transparent migration preserving every guest setting.

`scripts/uarm-sd-regression.py` now builds an opt-in SD variant of the existing
68K device probe. It mounts a disposable copy, creates a nonce-named file,
writes **16,401 patterned bytes in 513-byte calls**, closes and reopens it,
checks file size and every byte through VFS, and exports the card. An
independent host FAT12/16 reader checks the persisted file. A second emulator
process mounts the exported card and must read that existing file without
recreating it. A nonce and explicit create/reopen result prevent stale probe
reports from counting as success. The ordinary audio/touch probe does not
run the SD-writing checks.

Results: the recovered Zire session passes both rounds with the
original supplied image and host audio enabled (nonzero PCM was captured).
It also passes both rounds with the guest-formatted FAT16 MBR image and host
audio disabled, with no guest mute preference change. The latter exported
images pass the read-only filesystem check. A separate 32 MiB MBR/FAT12
control with 16 KiB clusters also passes both VFS rounds and the exported
card's read-only filesystem check, exercising the host FAT12 reader and a
guest write crossing a cluster boundary. Its evidence is in
`/tmp/pxa270-sd-vfs-zire-fat12/`. The first native TX harness run failed
after insertion because `launch` reported `m68k syscalls not supported`;
that run did not execute the VFS probe. The follow-up below resolves that
test failure and verifies the TX's VFS operations.
Separately, the TX's ordinary native ROM regression still passes audio,
preferences, scheduled alarms, MIDI, touch, saved-state restore, host mute
and the requested physical power cycle; evidence is in
`/tmp/pxa270-sd-followup-tx-device/`. The same complete native regression also
passes using the recovered Zire session, including a physical power cycle;
evidence is in `/tmp/pxa270-sd-followup-zire-device/`.
The unchanged failing launcher session fails at application launch after
insertion, so the test detects the original failure rather than merely
checking host filesystem consistency. Private evidence is in
`/tmp/pxa270-sd-vfs-zire-original-2/`, `/tmp/pxa270-sd-vfs-zire-muted/`,
`/tmp/pxa270-sd-vfs-legacy/` and `/tmp/pxa270-sd-vfs-tx/`.
The recovered copy is saved outside the repository as
`palm-dev/.local/zire-sd-test/zire72-sd-recovered-20261028.session`.

Example, using private user-supplied assets:

```sh
python3 scripts/uarm-sd-regression.py --device zire72 \
  --session /path/to/initialized.session --image /path/to/card.img \
  --toolchain-root /path/to/palm-toolchain
```

Use `--initial-tap X Y` if a dialog or the probe must be dismissed before
installation, and `--host-muted` for the host-audio-disabled control. This
script does not reset Palm OS, change its sound preferences, or overwrite
the input card. Its output contains private guest data. Native SD mount and
file operations after recovery are established; automatic repair of the
older stalled guest driver, all card formats/capacities, SDIO, and browser
hotplug remain outside this verification.

**TX automation follow-up (2026-10-28):** A temporary trace of the existing
PACE/SD guard establishes that acceleration is suspended during the TX's
insertion-triggered restart, then restored after MMC activity and 500 ms of
emulated idle time. In the supplied session, commands begin near 10 seconds
of guest boot time, acceleration returns near 11 seconds, and UI
initialization follows near 15 seconds. The old harness's fixed ten seconds
of host waiting was insufficient. No change to the guard or processor model
was needed for this result.

The restart reopens Date & Time preferences in this session. PACE is
available at that point, but an injected 68K syscall cannot find its expected
`EvtGetEvent` boundary while that native UI remains open. A normal tap on
Done returns to the launchable UI. The first control also found that the
probe installed immediately before resetting was absent afterward; moving
installation after the restart avoids depending on that new RAM database
having been committed to NVFS.

The SD harness now retains its mount settling interval, polls the existing
`automation-status` readiness signal with a bounded timeout, optionally
sends an explicitly requested `--post-insert-tap X Y`, and installs the
probe after boot/dialog handling. It does not automatically dismiss arbitrary
dialogs, alter Palm sound preferences, bypass playback, or relax MMC state
checks. The native production TX binary passes both rounds with the
guest-formatted FAT16 card: create/write/close/reopen/read, independent host
comparison, and reading the existing 16,401-byte file after export into a
fresh emulator process. Evidence: `/tmp/pxa270-tx-sd-ready-2/`.
The updated install-after-mount path also passes both rounds on the
recovered Zire with the original FAT16 superfloppy; evidence is in
`/tmp/pxa270-zire-sd-ready/`.
The production TX also passes both rounds with host audio disabled, without
changing Palm's sound preferences; evidence is in
`/tmp/pxa270-tx-sd-ready-muted/`. The TX's exported FAT16 image passes the
read-only filesystem check.
The unchanged legacy Zire launcher is still a negative control with the
updated harness: UI/PACE readiness reports ready, but installation cannot
prepare a syscall after insertion and the run fails without producing a
successful VFS report. Evidence is in
`/tmp/pxa270-legacy-sd-ready-negative/`; waiting for boot does not repair or
hide that saved audio-driver stall.

For the supplied TX test session, both the initial and post-restart dialog
are dismissed at `(35, 306)`:

```sh
python3 scripts/uarm-sd-regression.py --device tx \
  --session /path/to/private-tx.session --image /path/to/card.img \
  --toolchain-root /path/to/palm-toolchain \
  --initial-tap 35 306 --post-insert-tap 35 306
```

This resolves the reproduced TX automation blocker for this session and
establishes the sampled TX SD operations. General syscall injection from
native-only application loops, other boot dialogs, and other SD scenarios
remain outside these controls. PXA-037 remains open for the origin and safe
automatic recovery of the older Zire saved audio-driver stall.

**Fresh-boot native-audio transitions (2026-10-28):**
`scripts/uarm-audio-transition-regression.py` adds a separate opt-in device
probe mode. It constructs a four-second, 8 kHz, unsigned 8-bit mono PCM WAV
containing a 500 Hz square wave, and calls `SndPlayResource` with unity gain
and `sndFlagSync`. It does not use the emulator's system-sound or simple-tone
hooks. Reports include a fresh nonce, playback count, entry/return phase,
error and guest tick duration; captured native PCM must have sufficient
duration and the expected pitch. Saving the emulator can temporarily drain
SDL's host queue, so the pitch check uses cycle periods rather than treating
host underrun silence as part of a tone cycle.

The Zire control starts with a fresh ROM reset under the production emulator,
completes the supplied ROM's calibration/setup, then tests native playback.
It saves after PCM begins, restores that snapshot in a new process, and
requires more than two seconds of the remaining native waveform and the
original call's successful return. It then requests power-off during a new
waveform, wakes, verifies a subsequent waveform, restores the saved powered-off
state in another process and repeats, and finally resets during native
playback and tests a new call after completing setup again.

The fresh Zire passes these controls. Initial playback returns in 408 ticks
at 100 Hz, active restore returns the same report and produces 160,780 active
frames, and playback after wake, powered-off-state restore and reset returns
success in 403, 402 and 410 ticks respectively. Pitch is approximately 500 Hz
(the median-period estimator reports 501.1 Hz). The saved power-manager chunk
reports **mode 3, Sleep**, and the SoC's sleeping flag is set; a dark LCD alone
was not used as proof of entering Sleep. Evidence is in
`/tmp/pxa270-zire-native-transitions-fresh/`.

The production TX passes the same fresh-boot matrix. Initial playback and
its active restore return in 407 ticks at 100 Hz; subsequent calls after
wake, saved-Sleep restore and reset return in 408, 410 and 406 ticks.
The active restore produces 161,876 active frames. Its saved CPU/power
state also confirms mode 3, Sleep, and power-off is deferred about 4.46
seconds. Evidence is in `/tmp/pxa270-tx-native-transitions-fresh/`.
For that supplied TX session the corresponding invocation is:

```sh
python3 scripts/uarm-audio-transition-regression.py --device tx \
  --session /path/to/private-tx.session --toolchain-root /path/to/palm-toolchain \
  --initial-tap 35 306 --reset-first --post-reset-tap 35 306
```

The ROM defers the power-button shutdown until synchronous playback finishes:
the Zire's display turns off about 4.47 seconds after the request. Therefore
this establishes a power request during playback and native audio after a
real Sleep/wake cycle, **not an AC97 DMA transfer interrupted by entering
Sleep**. The active snapshot and reset cases do interrupt the native playback
path. The reset test checks a new call after boot; it does not expect an
aborted pre-reset call to resume.

An earlier reset trial produced no PCM because calibration owned the pen
input even after CLI application launch reported success. Screenshots showed
the calibration target rather than the playback form. The test now accepts
an explicit, repeatable post-reset tap sequence and verifies the new native
call's nonce, completion and PCM. That trial is not evidence of an audio-driver
failure. The supplied Zire ROM's tested post-reset sequence is:

```sh
python3 scripts/uarm-audio-transition-regression.py --device zire72 \
  --session /path/to/private-zire.session --toolchain-root /path/to/palm-toolchain \
  --initial-tap 35 345 --reset-first \
  --post-reset-tap 292 292 --post-reset-tap 27 27 --post-reset-tap 160 160 \
  --post-reset-tap 52 302 --post-reset-tap 267 305 --post-reset-tap 267 305 \
  --post-reset-tap 43 305 --post-reset-tap 38 306
```

The unchanged legacy launcher session is an independent negative control:
the same standalone native WAV call enters playback but produces no PCM,
**without inserting any SD card**. The form remains at “Native WAV playing”
and a failure snapshot is retained. This isolates the old guest audio state
from FAT mounting and SD transport. Evidence is in
`/tmp/pxa270-zire-native-legacy-negative/`. The current fresh-boot transition
matrix did not recreate that stall; this does not prove every audio/power
interleaving safe or identify the historical event that created the old
state. Automatic migration of that old state remains unimplemented.

The ordinary sound/touch probe's generated 68K machine code is byte-for-byte
unchanged with native-audio mode disabled, and its PRC still builds and passes
the packaging validator. All sessions, PCM and exported guest databases are
private test outputs; no ROM or supplied session was modified or committed.

### PXA-038 — A held physical key is lost on sleep-exit reset

**Priority: high. Evidence: reproduced.** When a queued physical power-key
press woke the processor, resetting the keypad controller cleared its matrix
state even though the host had not released the key. The native test command's
separate timed-key path already reapplied its held key; browser key events did
not. This is a reproduced input-state discrepancy; the successful post-fix
test in PXA-036 links it to the Voice Memo behavior, although the exact guest
path has not been independently traced.

**Repair status (2026-10-28):** Track physical key events and reapply keys still
held when the PXA270 sleep-exit reset finishes. A regression exercises a held
power key through sleep wake, reset, manual matrix scan, and subsequent
release. A timed key release also leaves a simultaneous physical hold intact.

### PXA-039 — Intermittent native drag failure on Zire 72 and Palm TX

**Priority: medium. Evidence: reproduced.** During native device
regressions, a drag was recorded as a stationary contact or a gesture was
missing, while the other gestures completed. Other runs passed. The observed
failures occurred while another emulator or build was running. It is not yet established whether this
is guest touch sampling, event scheduling, the synthetic input driver, or host
load. Trace the queued pen points and guest sampling on a failing run, and
repeat against the browser and a real device before declaring touch reliable.

**2026-10-30 follow-up:** A Palm TX release rerun also recorded only the drag's
start point: `(35, 120, 35, 120, 0, -1, -1)`. No second emulator or build was
scheduled by this audit during that run. The prior TX native run passed; an
isolated repeat from the unchanged original session passed the full native
suite, including touch, restore and host mute. Failure artifacts are `/tmp/pxa270-power-input-release-native-tx/`, with the assertion
in `/tmp/pxa270-power-input-release-rom-qa.log`. The touch driver and input
code have not been changed to conceal this failure. This extends PXA-039 to TX;
it does not establish that host load caused either device's failure. The passing
repeat is in `/tmp/pxa270-power-input-retry-rom-qa.log`; touch determinism remains
open.

### PXA-040 — Instruction-cache tags truncate upper virtual address bits

**Priority: high. Evidence: reproduced during verification.** The cache index
and line offset consume 22 address bits, leaving a 10-bit tag. Although the
stored tag uses the appropriate type, the fetch path narrowed the calculated
tag to `uint_fast8_t`. On the tested native platform this is eight bits, so
cacheable addresses 1 GiB apart could return the same cached instruction even
when their MMU mappings point to different physical code.

**Repair status (2026-10-28):** The fetch temporary now uses the same
`CACHE_TAG_TYPE` as the stored tag. A regression alternates between two
cacheable virtual sections 1 GiB apart with distinct instruction words; it
failed before the repair and passes afterward. This defect predates the repair
pass and was exposed while reviewing the modified instruction-cache path.

### PXA-041 — AC97 ignores DMA disable, end-of-chain and restored request levels

**Priority: high. Evidence: reproduced.** The PXA27x manual §13.6 and
Tables 13-8/9/13/17/21 specify GCR.nDMAEN, FIFO service requests, receive
end-of-chain interrupts and their status clearing. The model masked nDMAEN
out of GCR writes and always issued DMA requests at the FIFO threshold. It
never received DMA end-of-chain callbacks, did not set receive EOC, and
omitted the raw FIFO summaries in GSR. Loading an AC97 snapshot did not
recompute request lines or its interrupt. These are additional handshake and
persistence gaps beyond the UART/SSP/MMC cases already repaired.

**Repair status (2026-10-28):** All five FIFO request lines respect nDMAEN and
are recomputed on GCR writes and snapshot load, while FIFO service status
remains independent of DMA enable. The three receive FIFOs register word-wide
DMA endpoints. A final descriptor or no-descriptor completion with unread
FIFO data sets EOC and raises its interrupt independently of the AC97 FIFO
interrupt-enable bits; an empty FIFO suppresses EOC.
The interrupt remains latched until the dedicated status clear described in
the register tables. A combined FIFOE/EOC clear preserves EOC. GSR now reports
the five raw FIFO summaries. No snapshot format change is required because
these are derived lines and the existing snapshot already stores GCR, status
and FIFO contents.

Five focused tests cover all request lines, enable/disable and stale snapshot
repair, actual transmit and receive bursts, all three receive EOC sources,
empty-tail suppression, dedicated clearing, a two-descriptor chain and
restoration before and after its final completion. The original enable/disable
and EOC regressions failed before the repair and pass afterward. Complete
AC-link reset, cold/warm reset, shutdown, frame timing, invalid DMA configurations
and physical-hardware comparison remain open; this does not certify the whole
AC97 model.

### PXA-042 — AC97 halfword FIFO reads overwrite the host buffer

**Priority: high. Evidence: reproduced.** The AC97 MMIO callback accepts a
two-byte read but passed the caller's buffer to a FIFO routine that writes a
four-byte word. PCM, microphone and modem reads could overwrite two bytes
beyond the requested buffer. The PXA27x reference specifies word-oriented FIFO
transactions; handling an unsupported access must still remain safe for the host.

**Repair status (2026-10-28):** FIFO reads now use a local word and copy only
the requested width into the caller's buffer. The regression checks the
returned low halfword and an adjacent sentinel for all three FIFOs; the sentinel
was overwritten before the repair and remains intact afterward. This retains
the existing halfword-access compatibility behavior; deciding the guest-visible
response to every unsupported bus access remains a separate conformance task.

### PXA-043 — Host mute and backpressure alter the guest AC97/DMA clock

**Priority: high. Evidence: reproduced and repaired; native and optimized-module ROM checks passed.**
The native waveform checks exposed a current defect independent of the old
Zire snapshot. The four-second `SndPlayResource` call takes **1,182 guest ticks
at 100 Hz** with host audio disabled, versus about 400 ticks with output
enabled. `UpdateSchedulePcm` selected 14.7 kHz for host mute instead of the
44.3 kHz used for enabled output. Host backpressure (`SetPcmSuspended`) could
stop codec periodic work entirely while the guest CPU continued running,
leaving FIFO/DMA completion dependent on the host audio consumer. This is
not the guest's AC-link shutdown or a PXA power-mode transition.

The PXA270 path now keeps its existing 44.3 kHz codec schedule running
independently of host output enable/backpressure, preserving the task phase
when those controls change. Mute detaches the host output sink; backpressure
retains the existing bounded host queue without stopping hardware. In the
native frontend, backpressure holds the complete emulation timeslice until
the host consumer drains the queue, rather than stopping only the codec or
discarding buffered waveforms. The SDL cross-thread backpressure flag is
atomic and is cleared when audio is paused/restarted. Guest codec/FIFO
and DMA progress continues, while actual PXA Sleep/Standby gating remains
in effect. The other PXA revisions retain their existing scheduling policy.
This repair retains the existing approximate rate; it does not validate
every AC-link/codec rate, clock-enable register or power domain.

A new SoC regression starts a 4,096-byte AC97 TX DMA transfer, changes host
output/backpressure while it is active, then requires
completion and its end interrupt within the same guest-time interval with
host output enabled, muted, or suspended. Before repair the muted and suspended
cases retain RUN without completing. Muted output also filled a host queue
that was not being consumed. The new cases pass after repair, with output
suppressed when muted and existing queued PCM preserved across backpressure
changes. DMA completion is also checked after restoring a snapshot while
the host backpressure flag remains set.
Private before/after build evidence is in
`/tmp/pxa270-native-clock-red.log` and
`/tmp/pxa270-native-clock-pacing-build.log`. The final suite, including the
active-transfer and suspended-snapshot cases, is recorded in
`/tmp/pxa270-native-clock-final-test.log`. The full repaired suite
passes **141 tests in 14 suites** with AddressSanitizer/UndefinedBehaviorSanitizer,
and native and optimized WebAssembly builds complete.

The transition harness now also checks native WAV completion with host audio
disabled and requires the four-second operation to finish within six guest
seconds, with no host PCM capture. The before-repair mute timing is retained
in `/tmp/pxa270-native-muted-duration/`. With the final repair, both ROMs
pass the complete native transition matrix and the muted case: the four-second
resource call returns in **396 ticks at 100 Hz** with output enabled and
disabled. Evidence is in `/tmp/pxa270-clock-qa-native-zire/` and
`/tmp/pxa270-clock-qa-native-tx/`. The existing native TX regression also
passes exact ROM waveform comparisons, preferences, scheduled alarms, MIDI,
touch, power cycle, restore and host mute; evidence is in
`/tmp/pxa270-clock-paced-tx-regression/`.
Both optimized Node/WebAssembly ROM regressions also pass power cycling,
ROM audio, preferences, alarms, MIDI and touch; evidence is in
`/tmp/pxa270-clock-qa-wasm-zire/` and `/tmp/pxa270-clock-qa-wasm-tx/`.
This does not certify browser AudioWorklet behavior under heavy backpressure
or all physical codec rates and clock/power transitions.
Both devices also pass the final SD VFS test: 16,401 patterned bytes are
written, closed, reopened and verified, then read from the exported card in
a new process. The original images are unchanged, and the TX's exported
guest-formatted FAT16 image passes read-only fsck. Evidence is in
`/tmp/pxa270-clock-qa-sd-zire/` and `/tmp/pxa270-clock-qa-sd-tx/`; the
sequential validation summary is `/tmp/pxa270-clock-final-qa.log`.

The unchanged legacy Zire snapshot still fails the standalone native WAV
negative control with the final repair, before card insertion; evidence is
in `/tmp/pxa270-clock-final-legacy-negative/`. This is a demonstrated clock-coupling
bug; it has **not** been established as the event that created the older
Zire driver's persistent semaphore stall.

### PXA-044 — UART DMA receive errors can silently stall without an interrupt

**Repair status (2026-10-30):** Reproduced and repaired; native and optimized
WebAssembly builds and both devices' ROM regressions passed.

**Priority: high. Evidence: failing regression before repair.** Intel's PXA27x
Developer's Manual, §10.5.4 (printed p. 10-15), §10.5.5 and Table 10-17
(printed p. 10-27), specifies that any parity, framing or break error in the
receive FIFO sets `LSR[FIFOE]` independently of interrupt enables. With
`IER[DMAE]` set, that condition generates an unmaskable receive-error interrupt
and inhibits receive DMA until the CPU removes the erroneous characters.
The implementation instead gated both FIFOE and the interrupt on `IER[RLSE]`.
A guest using DMA with RLSE clear could therefore receive neither data nor an
interrupt explaining the stalled transfer.

`pxa_UART.cpp` now reports FIFOE independently of IER and enables the FIFO-error
interrupt whenever DMAE is set. The regression places each error type behind
seven good characters on all three UARTs. It verifies masked status reporting,
the unmaskable DMA-mode interrupt at the interrupt controller, independent TX
requests, inhibited RX requests, restoration of the pending error and FIFO,
PIO removal of the error, and automatic resumption of clean RX requests.
The test fails before the repair and passes afterward; private evidence is in
`/tmp/pxa270-uart-error-red.log` and `/tmp/pxa270-uart-error-green.log`.
No saved-state format change is required: interrupt and request levels are
reconstructed from the existing registers and FIFO contents.

The accompanying DMA checks also cover a delayed UART trailing-byte grant
that becomes an ordinary watermark request when new bytes arrive
(§10.4.2.6.2), including save/restore and untouched destination guard bytes.
On all three SSP ports, two short receive packets now exercise EOR descriptor
continuation, terminal EOR, restoration with an outstanding trailing-byte
request, exact sample contents, destination guards, and suppression of
ENDINTR for a partially consumed descriptor. These checks pass without an
SSP implementation change; they extend coverage rather than certify timing.
All 19 UART/SSP DMA tests pass with ASan/UBSan in
`/tmp/pxa270-uart-ssp-eor-test.log`.

The full suite passes **144 tests in 14 suites** with ASan/UBSan; native and
optimized WebAssembly builds complete. Evidence is in
`/tmp/pxa270-uart-ssp-build.log`. Both Palm TX and Zire 72 pass their native
power-cycle, ROM waveform, preferences, alarm, MIDI, touch, active-alarm
save/restore and host-mute regressions. Both optimized Node/WebAssembly ROM
checks pass power cycling, ROM audio, preferences, alarm, MIDI and touch.
Both also pass SD VFS creation, write, close/reopen, host byte comparison and
remount in a fresh process: **16,401 patterned bytes** survive, and the source
guest-formatted FAT16 image is unchanged. The six sequential run results are
in `/tmp/pxa270-uart-ssp-rom-qa.log`, with private artifacts in
`/tmp/pxa270-uart-ssp-{native,wasm,sd}-{zire72,tx}/`. These checks use initialized
sessions; they do not establish the origin of the legacy Zire audio-driver
stall or certify browser host pacing or physical peripheral timing.

**Unresolved specification question:** DCSR's EORJMPEN/EORSTOPEN descriptions
in Table 5-18 of revision 280000-001 (Table 5-17 in 280000-003, printed p. 5-42
in both) say these controls have no effect in
no-descriptor mode and that the peripheral transfer completes on EOR.
Figure 5-9 (printed p. 5-47), however, places its NODESCFETCH stop decision
after the EORJMPEN/ENDINTR decision. The current implementation retains RUN
and the residual length after a partial EOR in no-descriptor mode. The existing
test asserts that behavior, which is not independent evidence of hardware
correctness. It is unchanged pending a hardware trace, applicable erratum or
clearer authoritative explanation. The separate PIO line-status gap found
during this review is repaired below in PXA-045. SSP live reconfiguration
and clock timing remain outside this repair.

### PXA-045 — UART line-status interrupts report too early and cannot be acknowledged

**Repair status (2026-10-30):** Reproduced and repaired; full builds, sanitizer
tests and both devices' final ROM checks passed (validation details below).

**Priority: high. Evidence: failing regressions before repair.** Intel manual
280000-003, §10.5.11 and Table 10-17 (printed pp. 10-27–29), requires an
ordinary parity, framing or break interrupt to wait until the erroneous
character reaches the receive FIFO head. LSR[4:1] remain latched until an
LSR read. Previously RLSE reported errors anywhere in the FIFO, LSR reads
had no acknowledgement effect, and overrun did not produce a line-status
interrupt. Recalculation could also reassert a just-acknowledged error.

The UART now latches each receive head's error only once, acknowledges the
individual error/overrun bits on LSR reads, and gives enabled line-status
interrupts priority over received-data interrupts. FIFOE and the unmaskable
DMA error continue to reflect erroneous characters still in the FIFO;
acknowledging LSR does not enable DMA to consume those characters.
UART snapshot version 3 stores whether the current receive head has already
reported its error. Versions 0–2 load with the old pending-error semantics;
a version-2 fixture explicitly checks that its error can now be acknowledged.

Four regressions cover all three ports' FIFO ordering, parity/framing/break
acknowledgement, pending and acknowledged snapshots, advancing to the next
bad character, non-FIFO sticky errors, and FIFO/non-FIFO overrun without
discarding buffered data. The prior DMA-error test now also requires its
interrupt to remain active after LSR acknowledgement. Before/after evidence
is in `/tmp/pxa270-uart-lsr-red.log` and `/tmp/pxa270-uart-lsr-final.log`.
Physical serial timing, break-duration detection, automatic baud/flow control
and full enable/disable semantics remain open.

### PXA-046 — Host and watchdog resets release physically held Palm buttons

**Repair status (2026-10-30):** Reproduced and repaired on both Palm board models;
both devices' final ROM checks passed (validation details below).

**Priority: medium. Evidence: failing regression before repair.** Sleep-exit
reset already reapplied held host keys, but host and watchdog resets reloaded
an empty keypad matrix. A physically held power/application-key combination
therefore disappeared until the host sent another key-down event. Resetting
the keypad controller does not open an external physical switch; the reset
contract is distinct from controller configuration (Intel §3.4.7/Table 3-2
and chapter 18).

Held switches are now reapplied by the common PXA reset hook, covering host,
watchdog and sleep-exit resets. A test holds power and application keys,
resets, reconfigures the matrix scan, and verifies both held states and
independent releases on Zire 72 and TX. The existing sleep-exit hold test
also passes. Before-repair evidence is in
`/tmp/pxa270-reset-held-keys-red.log`.

### PXA-047 — Wake discards elapsed OS-timer ticks in an active PI domain

**Repair status (2026-10-30):** Reproduced and repaired; full builds, sanitizer
tests and both devices' final ROM checks passed.

**Priority: high. Evidence: failing regression before repair.** Intel
§3.8.1.11/Table 3-24 and §3.8.1.12/Table 3-25 distinguish an off PI domain,
retained state with stopped clocks, and active clocks in sleep/standby.
With SL_PI=2 and no timer interrupt enabled, the scheduler batches OS-timer
updates until a future event. Wake replaced that schedule without delivering
elapsed ticks. Ten milliseconds asleep produced only 62 ticks after wake,
rather than approximately 32,500 plus post-wake execution.

Wake now delivers pending active-PI timer ticks before a sleep-exit reset
captures retained state. The scheduler helper preserves fractional phase and
does not revive a gated task or duplicate a batch currently being dispatched.
A timer-triggered wake leaves that timer's in-flight scheduling to its caller.
The regression checks elapsed time after wake, rather than requiring a lazy
timer register to be updated while the CPU is asleep. Before-repair evidence
is in `/tmp/pxa270-active-pi-clock-red.log`.

The expanded SoC matrix covers standby, sleep and deep sleep; off, retained
and active PI states where valid; independent power-I2C retention, PVCR/PCMD,
CPU retention/reset, all four SRAM banks, PGSR register reset, and snapshots
while asleep. It excludes SL_PI=2 in deep sleep, which the manual forbids.
Another regression snapshots an active AC97 DMA transfer while asleep,
requires it to remain paused, then distinguishes standby continuation from
sleep-exit reset without a fabricated completion interrupt. The focused
52-test run is in `/tmp/pxa270-uart-sleep-focused-final.log`.
GPIO output/input holds, physical power-fault sequences, all reset classes,
clock/voltage transitions and hardware timing remain open; these tests do
not establish the origin of the legacy Zire audio-driver stall. OSCC writes
are still ignored by the clock-register model, so its programmable oscillator
behavior and distinct watchdog/hardware reset sensitivity are not certified.

**Final validation for PXA-045–047:** Native and optimized WebAssembly builds
complete, and **152 tests in 14 suites** pass with ASan/UBSan. Evidence is in
`/tmp/pxa270-uart-reset-final-build.log`. The retention matrix exercises 16
valid combinations of standby/sleep/deep-sleep and PI/power-I2C/SRAM settings.
All eight sequential ROM suites pass in
`/tmp/pxa270-uart-reset-final-rom-qa.log`, with private artifacts in
`/tmp/pxa270-uart-reset-final-{audio,native,wasm,sd}-{zire72,tx}/`:

- Both native WAV suites pass active playback restore, actual mode-3 Sleep/wake,
  saved-Sleep restore, reset during playback followed by new playback, and
  host-mute timing. TX uses `--reset-first --post-reset-tap 35 306`, as required
  by the saved-session negative control below. Four-second calls complete in
  396–397 ticks at 100 Hz. The ROMs defer power-off until synchronous playback
  finishes; active-DMA low-power behavior is checked by the SoC regression,
  not claimed as a real-ROM Sleep-entry observation.
- Both normal native suites pass power cycling, ROM waveform comparisons,
  preferences, scheduled alarms, MIDI, touch, active-alarm restore and host mute.
- Both optimized Node/WebAssembly suites pass power cycling, ROM audio,
  preferences, alarms, MIDI and touch.
- Both SD VFS suites preserve 16,401 patterned bytes through write, close/reopen,
  export, host byte comparison and remount in a fresh process. The original
  guest-formatted FAT16 image remains unchanged.

### PXA-048 — The saved TX network session also stalls direct native WAV playback

**Status (2026-10-30): existing saved-session failure reproduced on the committed
baseline; origin remains open.**

**Priority: medium. Evidence: runtime negative control.** Running the native WAV
transition probe on the unreset `palmtx-network.session` does not finish its
first synchronous native WAV attempt or produce sustained PCM. The UI remains at
“Native WAV playing.” This is separate evidence from the ordinary ROM sound
compatibility test; a passing system-beep test alone does not validate this path.

The same session and probe reproduce the stall on a native binary built from
`c24327ff`, before PXA-045–047. The current failing run is in
`/tmp/pxa270-uart-reset-audio-tx/`, and the baseline negative control is in
`/tmp/pxa270-uart-reset-baseline-tx-negative/`. The earlier successful TX native
transition run (`/tmp/pxa270-clock-qa-native-tx/`) explicitly reset before its
first playback; the initial follow-up accidentally omitted that prerequisite.
Resetting only the private loaded copy and dismissing Date/Time passes the
complete native WAV transition suite with the final repairs; evidence is in
`/tmp/pxa270-uart-reset-final-audio-tx/`. This does not repair or explain the
original saved state.
The exact blocking callee has not been traced in this TX control.
Whether it shares the origin or semaphore failure of the legacy Zire state
(PXA-037) has not been established. Preserve both negative controls when
investigating that origin.

### PXA-049 — GPIO sleep-state, output hold and receiver hold have no effect

**Repair status (2026-10-30):** Reproduced and repaired for the modeled digital
GPIO path; native, optimized WebAssembly and legacy-snapshot ROM checks passed.

**Priority: high. Evidence: four failing regressions before repair.** PGSR and
PSSR[PH/RDH] were stored but did not affect GPIO operation. GPIO configuration
changes could replace supposedly held outputs, and sleep-exit reset discarded
their physical levels. The relevant references are Developer's Manual
§§3.8.1.2/3.8.1.8/3.8.1.9 and 24.4.1, and PXA270 EMTS Table 4-2.

Sleep now loads the GPIO output latches from PGSR; standby retains the existing
outputs. The held direction and level are independent of subsequently programmed
GPIO registers and survive sleep-exit reset until PH is cleared or PCFR[PO]
releases them at wake. External input levels also survive that reset, while
the GPIO control registers still reset. RDH inhibits normal input sampling and
new GPIO edge status; disabled samples are represented as zero, not asserted
as a specified electrical read value. PCFR[RO] can override a sleep/deep-sleep
receiver hold but not a power-on/watchdog reset hold. Wake detectors use their
independent external-input path.

Keypad column outputs now contribute their active level to GPIO readback and
standby capture. A held-low column cannot produce a key wake; a column held high
by PGSR can. Releasing PH also resamples an already-closed key, rather than
waiting for another key transition. This required correcting synthetic sleep
tests to program their column sleep level, rather than assuming the keypad could drive through a low
held pad. Automatic scan timing remains approximate.

GPIO snapshot version 1 stores the held pad state; power snapshot version 4
stores whether RDH originated in sleep. Legacy mode-3 GPIO snapshots reconstruct
hold from retained GPIO/PGSR configuration. Older standby states use their saved
pin levels; alternate-function pad history not modeled at creation is not certified.
Older power states infer RDH origin from available mode/reset flags. An old awake snapshot cannot
recover a physical held state that was never recorded. The native-audio harness
accepts both power chunk versions 3 and 4 when checking actual sleep entry.

Regressions cover all four banks, register writes behind a hold, snapshot
restoration, sleep-exit reset, automatic release, receiver/wake separation,
legacy GPIO import and keypad column polarity. Before-repair evidence is in
`/tmp/pxa270-gpio-hold-red.log` and `/tmp/pxa270-gpio-keypad-column-red.log`.
The additional PH-release regression failed before its resampling repair;
evidence is in `/tmp/pxa270-gpio-keypad-release-red.log`.
The implementation does not yet model analog pull strengths, voltage-domain
removal, deep-sleep pad timing, PCFR[FS/FP] special memory-pad floating, every
alternate-function pad override or PUCR's UEN output overrides. These remain
part of the GPIO/power conformance work, not certified by these repairs.

### PXA-050 — WEMUX2 selects the wrong GPIO wake input

**Repair status (2026-10-30):** Reproduced and repaired; both devices' final ROM
checks passed.

**Priority: high. Evidence: failing routing regression.** Developer's Manual
Table 3-17 assigns WEMUX2 values 1–4 to GPIO38, 53, 40 and 36. The code used
2–5, missing a valid selection and accepting a reserved one. The corrected
decoder is checked for both edges, nonselected pins, reserved/disabled
selections, standby/sleep acceptance and deep-sleep rejection. Existing
single-pin tests were corrected to the manual's encoding. New matrices also
cover both WEMUX3 inputs, every direct GPIO wake input and RTC/PI wake gating
across the valid power modes, including masked or inactive PI sources.

### PXA-051 — GPIO callbacks can recurse and overwrite another pin's new level

**Repair status (2026-10-30):** Reproduced and repaired; both devices' final ROM
checks passed.

**Priority: high. Evidence: bounded failing regression.** GPIO recalculation
notified clients before publishing the new bank value. A callback that changed
another input in the same bank could repeat the original notification and
then have its new level overwritten by the outer calculation. An unbounded
client could overflow the host stack. The regression deliberately stops
recursing after the first reentry; before repair it records two callbacks
instead of one and loses the changed input level.

Levels and edge status are now published before invoking clients, preserving
nested input changes. Before-repair evidence is in
`/tmp/pxa270-gpio-callback-red.log`; the test also checks the falling transition.

### PXA-052 — MSL and USIM GPIO wake inputs and card-detect status are missing

**Repair status (2026-10-30):** Reproduced and repaired at the external input
and power-manager routing boundary; both devices' final ROM checks passed.

**Priority: high. Evidence: two failing regressions before repair.** The GPIO
edge route ignored PWER's MSL input on GPIO83 and USIM detector on GPIO116.
PUCR[UDETS] also never updated from external card-detect edges. The relevant
definitions are Developer's Manual Tables 3-17 and 3-27.

Enabled rising edges on GPIO83 now latch EDBB and wake standby/sleep. GPIO116
detects both edges when PUCR[EN_UDET] is set, toggles UDETS while awake or
sleeping independently of wake enable, and wakes standby/sleep only when
WEUSIM is also enabled. These inputs do not wake deep sleep. Tests cover
both edge polarities and enable combinations, unchanged levels, status and
power-mode rejection; before-repair evidence is in
`/tmp/pxa270-gpio-extra-wake-red.log`. This does not implement MSL/USIM data
transport or their analog/supply behavior; those remain PXA-026 work.

**Final validation for PXA-049–052:** All **165 tests in 14 suites** pass with
ASan/UBSan, and native and optimized WebAssembly builds complete; evidence is
in `/tmp/pxa270-gpio-release-final-build.log`. All eight sequential ROM suites
pass in `/tmp/pxa270-gpio-final-rom-qa.log`, with private outputs in
`/tmp/pxa270-gpio-final-{audio,native,wasm,sd}-{zire72,tx}/`:

- Both native WAV transition suites pass active playback restore, actual mode-3
  Sleep/wake, saved-Sleep restore, reset during playback followed by new playback,
  and host-mute timing. The saved power-v4 state is checked by the updated harness.
  TX uses its documented reset-first prerequisite (PXA-048).
- Both ordinary native suites pass power cycling, ROM waveform comparisons,
  preferences, scheduled alarms, MIDI, touch, active-alarm restore and host mute.
- Both optimized Node/WebAssembly suites pass power cycling, ROM audio,
  preferences, alarms, MIDI and touch.
- Both SD VFS suites preserve 16,401 patterned bytes through write, close/reopen,
  export, host byte comparison and remount in a fresh process. The source
  guest-formatted FAT16 image is unchanged.

Two additional real-ROM controls load the pre-change **GPIO-v0/power-v3 sleeping
snapshots** from the PXA-045–047 run, wake through the physical power-key path,
install a fresh nonce-bearing probe, and require new native WAV playback and
report completion. Both pass in `/tmp/pxa270-gpio-legacy-sleep-qa.log`, with
private artifacts in `/tmp/pxa270-gpio-legacy-sleep-{zire72,tx}/`; four-second
playback completes in 396 ticks at 100 Hz on both. These verify a legacy sleeping
state import, not recovery of the unrelated stalled original sessions. The ROMs
still defer sleep entry until synchronous WAV playback completes; active-DMA
low-power behavior remains covered by the separate SoC regression.

### PXA-053 — Remaining reset inputs and special wake sources need models

**Status (2026-10-30): partially addressed by PXA-054/055 below; remaining
physical timing and wake sources are open.**

**Priority: high.** Timed GPIO reset now has its own duration qualification,
low-power wake phase and reset-retention class. Battery/VDD pins now drive
functional deep-sleep/notification/recovery paths. The implementation and exact
verification boundaries are recorded in PXA-054/055.

External nRESET still lacks its independent physical timing/reset sequence.
Exact nRESET_OUT timing, flash recovery, supply ramps, PLL transitions and
voltage-command completion are not certified. USB client/host wake events have
no complete device/transport source yet (PXA-024/026). These remain open alongside
the special pad and electrical boundaries in PXA-049; digital GPIO and fault
regressions do not certify those absent sources.

### PXA-054 — Timed GPIO reset and its retention class

**Status (2026-10-30): digital input model implemented and verified; the
electrical/clock timing limits below remain open.**

**Priority: high.** Added an explicit active-low GPIO1 reset input, with normal/
idle qualification of four 13-MHz cycles (308 ns at integer-nanosecond resolution,
EMTS 280002-006 Table 6-5), independent of direction/alternate function. An
unconnected physical reset input defaults inactive. Pulses cancel on release;
frequency-change inhibit restarts qualification when explicitly released. Low-power
entry uses the separate 100-µs wake phase, followed by more than 1 ms with supplies
stable before GPIO reset. Board-facing `SocPXA` setters supply reset, power-good
and frequency-change state; these are digital inputs, not an analog PLL model.

GPIO reset restarts the CPU and resets peripheral logic while retaining the RTC,
memory-controller registers, CCCR/CKEN/OSCC, turbo state and PCFR GPR_EN/GPROD.
It latches RCSR.GPR and, for sleep/deep-sleep origin, SMR. The CPU remains held
until release and for at least 230 ns. A low-power reset source left asserted is
disabled so boot can proceed. A fired source requires software reconfiguration.
The developer manual's explicit GPR_EN-retention statement is applied alongside
its requirement to reconfigure a fired source, also repeated in EMTS Table 6-5
note 1; neither is treated as permission for an immediate repeated reset loop.

Power chunk v5 preserves physical levels, qualification phases and deadlines.
Deadlines are rebased when reset restarts the scheduler's time origin. Existing
v0–v4 power snapshots default absent physical inputs inactive. Scheduler format
is unchanged. The ROM QA sleep assertion now reads the stable versioned prefix.

**Verification:** all 179 tests in 15 suites pass under ASan/UBSan
(`/tmp/pxa270-power-input-final-sanitizers.log`). Native and optimized WASM
builds pass; both ROMs' results and the touch retry are recorded below.
RTC callback phase remains a separate open check (PXA-056).
The nRESET_OUT waveform has no external pin model. Its assertion latency
(6–8 oscillator cycles), flash chip-select
recovery timing, frequency/voltage sequencing and analog supply ramp delays are
not modeled. CCSR readback and writable OSCC behavior remain incomplete; this
check covers retention of the stored clock state. External hardware nRESET
remains a separate open reset class.

### PXA-055 — Physical battery/VDD fault handling and shared interrupt status

**Status (2026-10-30): digital input model implemented and verified; the
electrical/clock timing limits below remain open.**

**Priority: high.** Added physical nBATT_FAULT/nVDD_FAULT levels and PMCR
write-one-to-clear BIDAS/VIDAS/INTRS. Enabled faults wake standby/sleep before
notification. IAS selects the shared PWR_I2C interrupt (source 6) or the XScale
imprecise abort, with FSR `0x406` and LR_abt = next instruction + 4 (XScale
Core Manual §2.3.4.4, Table 2-14 and §7.2.6). This entry preserves CPSR.F
and the prior ARM/Thumb SPSR; existing exception callers remain PXA-057. The
fault interrupt and the I2C peripheral cause are independently latched and ORed; acknowledging either cannot
clear the other. IC chunk v1 retains both sources and migrates v0 snapshots.
Sleep-exit also reasserts a retained PMCR.INTRS cause after resetting the IC.

A fault with its IDAE clear forces deep sleep, sets PSSR.BFS/VFS, powers off
SRAM and overrides PI/power-I2C retention. PMCR fault status is not set on this
path. Fault entry clears previously latched GPIO/RTC alarm requests, restores the
GPIO0/1-only wake policy, clears keyboard wake configuration, and blocks other wake sources even if wake registers are rewritten.
An asserted battery fault inhibits deep-sleep exit. VDD is not sampled while
deep sleep is established; it is checked on attempted recovery. PSLR.IVF masks
VDD in sleep, and the explicit supplies-stable input represents completion of
the wake supply timer before VDD faults can be delivered. A fault handler that
enters deep sleep with IDAE still enabled also receives the restricted policy.
Physical levels and pending notifications survive snapshots and warm resets.

**Verification:** all 179 tests in 15 suites pass under ASan/UBSan
(`/tmp/pxa270-power-input-final-sanitizers.log`). Native and optimized WASM
builds pass; both ROMs' results and the touch retry are recorded below.
Fault recognition occurs at an emulated instruction boundary; outstanding bus
transactions, the voltage-command sequencer, the specified variable fault-entry
latency and SYS_DEL/PWR_DEL/PLL analog timing are not modeled. USB wake,
external nRESET timing and special pad/supply behavior remain open under PXA-053.

#### Shared verification for PXA-054/055 (2026-10-30)

Fourteen new regressions exercise GPIO qualification in normal/idle and all
three low-power modes, rejected short pulses, explicit frequency-change inhibit,
stable-supply waiting, reset release/hold and mid-pulse snapshots, GPIO reset
retention on both Palm configurations, PMCR W1C/shared IRQ causes, ARM/Thumb
abort status/link/FIQ masks, fault retention overrides and wake restrictions,
VDD wake guarding, stale wake clearing and retained fault IRQ reassertion.
All **179 tests in 15 suites** pass under ASan/UBSan. Native and optimized
WASM builds also pass (`/tmp/pxa270-power-input-release-build.log`).

| ROM check on the resulting build | Zire 72 | Palm TX |
| --- | --- | --- |
| Native audio, preferences, alarms, MIDI, touch, restore, host mute and power cycle | Pass | Pass on isolated repeat; one drag failure retained under PXA-039 |
| Optimized WASM, including power cycle, audio, alarms and touch | Pass | Pass |
| SD VFS write/reopen/export and a fresh-process remount | Pass | Pass |
| Native WAV active restore, sleep/wake, sleeping-state restore, reset and host mute | Pass | Pass with reset-first input per PXA-048 |
| Legacy sleeping power-v3/GPIO-v0 and power-v4/GPIO-v1 imports, wake and fresh nonce WAV | Both pass | Both pass |

The final native/WASM/SD results are in
`/tmp/pxa270-power-input-release-rom-qa.log` (Zire native, and the retained TX
drag failure), `/tmp/pxa270-power-input-retry-rom-qa.log` (TX native repeat,
both optimized WASM runs and Zire SD), and the **TX SD and both audio entries**
in `/tmp/pxa270-power-input-final-rom-qa.log`. Earlier native/WASM entries in
that last file preceded the final fault-entry clearing/IRQ follow-up and were
superseded by the release/retry runs. Legacy imports are recorded in
`/tmp/pxa270-power-input-legacy-qa.log`.

Private artifacts use `/tmp/pxa270-power-input-{release,retry,final}-*/` and
`/tmp/pxa270-power-input-legacy-power{3,4}-{zire72,tx}/`. Each SD run preserved
16,401 patterned bytes through close, export and remount, with host byte
comparison and an unchanged input image. Four-second native WAV calls completed
in 396 guest ticks at 100 Hz on both ROMs, including all four legacy imports.
Those imports do not repair the unrelated stalled original sessions documented
in PXA-037/048. The Zire baseline is the clean quiet launcher; TX native WAV uses
the already documented reset-first baseline.

Timed reset/fault assertions are covered by SoC tests. The ROM suites check
ordinary device operation and compatibility; they do not inject these physical
pins into a real board, certify analog timing or close PXA-039. No ROM, session,
card image or captured private audio is included in the source changes.

### PXA-056 — Retained RTC scheduler phase across warm resets is unverified

**Status (2026-10-30): open; source-confirmed scheduling boundary, no dedicated
regression yet. Priority: medium.** `SocGeneric::Reset()` restores the initial
scheduler. Sleep-exit and GPIO reset reload RTC registers/functions, but do not
restore the scheduler's remaining interval for the 1-ms periodic/stopwatch task
or the 1-Hz alarm poll. A reset between callbacks therefore starts a new callback
phase. Preserving `millisecondPhase` inside the RTC is not sufficient to preserve
that pending fractional millisecond. RCNR has its separate host-clock policy;
this finding does not establish loss of the counter register.

Add a reset just before an RTC periodic boundary, including a sleeping state
restore, and preserve/rebase the surviving RTC tasks' deadlines. Then check
calendar/alarm poll latency against the existing host-time policy. The GPIO
reset tests in PXA-054 establish register retention and reset-input timing, not
continuous RTC oscillator/callback phase across resets.

### PXA-057 — Other CPU exception entries discard the saved FIQ mask

**Status (2026-10-30): open; source-confirmed, no dedicated regression yet.
Priority: medium.** While checking the new asynchronous fault path, review found
that existing precise data/prefetch abort and undefined-instruction callers of
`cpuPrvException()` pass mode/I without retaining CPSR.F. The helper assigns F
from those bits, so a previously masked FIQ can become enabled. The new physical
fault abort explicitly preserves F and saves the prior ARM/Thumb CPSR; that does
not repair these older callers. Add masked/unmasked FIQ cases for all exception
classes, then retain F except for entries that explicitly set it (for example,
FIQ). The core exception ledger remains open.

### PXA-058 — Watchdog SMR qualification conflates idle/standby with sleep

**Status (2026-10-30): open; source-confirmed, no dedicated regression yet.
Priority: medium.** `SocPXA::OnWatchdogReset()` adds RCSR.SMR whenever the common
`sleeping` flag is set. That flag also represents idle and standby. Intel §3.4.5
specifies both WDR and SMR for a watchdog reset during sleep; the generic flag
therefore does not establish the required reset cause. Add a watchdog with an
active PI timer in standby and compare idle/standby versus sleep/deep-sleep
causes. Qualify SMR using the PXA270 power mode, preserving other reset-status
bits. The new GPIO reset class already distinguishes standby from sleep/deep
sleep; the older watchdog path still needs this correction.

## Coverage ledger and remaining work

This ledger is the boundary of the present check, not a list of areas certified as
correct. “Sampled” means only the stated examples were tested; “reviewed” means
source and selected manual sections were inspected. Every unchecked item remains
open for a complete processor verification.

The highest-priority remaining implementation work is:

1. Extend DMA handshake and end-of-receive validation to the remaining peripherals,
   descriptor modes and hardware timing, including the no-descriptor EOR
   specification question above (PXA-003, PXA-011–013, PXA-035, PXA-041 and PXA-044).
2. Finish external nRESET, physical timing and the remaining wake inputs, then finish
   special GPIO pad holds, USB wake sources and clock/voltage transitions
   (PXA-016–018, PXA-022, PXA-030, PXA-047, PXA-049 and PXA-053).
3. Trace the origin of the older saved Zire audio-driver stall and the TX
   saved-session native WAV failure (PXA-048); retain the
   demonstrated TX readiness/dialog handling and both devices' reset and
   VFS recovery controls (PXA-037). Implement USB client endpoint transport,
   FIFO and DMA, and model missing peripheral blocks required by the target
   boards (PXA-024/026).
4. Replace the approximate performance monitor and RTC oscillator behavior with
   validated models, and validate I2S shutdown and audio timing (PXA-015/023/025).
5. Expand ROM, device, save-state, errata and real-hardware coverage in the ledger.

| Area / manual chapter | What was checked | What is still required |
| --- | --- | --- |
| ARM/Thumb ARMv5TE core | ADD/ADC/SUB/SBC flags, conditions, CLZ, one ARM-to-Thumb transition; PXA-004/008 | Instruction decode/conditions, shifts and flags, multiplication/DSP/saturation, all Thumb operations, PC, banked registers, exceptions, SWP, load/store addressing, undefined/unpredictable cases; differential boundary tests |
| XScale CP14/CP15, caches and TLB | ID, cache-type fields, A, PID, PMU and fetched instructions during MMU transitions; PXA-005–009/025/034 | All register encodings and privilege/CPAR, CPWAIT, TLB maintenance/lockdown, cache operations and self-modifying code, debugger/PMU, actual C0 identity and cache word |
| MMU and memory aborts | Permission modes, warm-cache fetches, domain and coprocessor aborts; PXA-001/002 | Exhaust all section/large/small/tiny page formats, coarse/fine tables and AP subpages; translation/external abort timing, TLB invalidation and fault registers |
| Wireless MMX CP0/CP1 | WOR, byte arithmetic, coprocessor aborts and snapshot/injected-call round trips; PXA-002/019 | Obtain Intel guide; validate **every** instruction form, signed/unsigned/saturating lanes, shifts, alignment, flags, control registers, CPAR, load/store aborts and context switching against hardware or a validated oracle |
| DMA, chapter 5 | Memory copies and faults, compare/branch descriptors, UART/SSP trailing transfers and AC97 requests/EOC; PXA-003/010–013/031/041 | Exhaust all channels, descriptor combinations, widths and burst sizes, DALGN, request mapping, priority and bus errors; extend end-of-receive, save/restore and peripheral integrations and verify timing |
| Timers/watchdog, chapter 22 | Base and extended matches, clocks, GPIO synchronization/output, SSP frame events, watchdog, active-PI elapsed ticks at wake and snapshots; PXA-016–018/047 | Exhaust modes and rollover; validate frame timing and sync, add USB frame source, remaining low-power clock behavior and real hardware timing |
| Clocks/power/reset, chapters 3–4 | Mode-specific entry and wake, PI/power-I2C/SRAM retention, sleep-exit reset, paused/resumed or reset AC97 DMA, digital PH/RDH/PGSR behavior, GPIO/RTC/PI/keypad/MSL/USIM input routing, held keys across host/watchdog/sleep-exit resets, watchdog cause/RTC trim retention and snapshots (mode-specific SMR remains PXA-058); PXA-018/020/022/030/046/047/049–055, plus timed GPIO reset and digital fault inputs | External nRESET, exact reset/power-supply/PLL timing, USB wake, special pad floating/pull behavior, remaining reset classes/domains and clock/voltage transitions; PXA-053–055 |
| RTC, chapter 21 | Counter, trim, calendar, stopwatch and periodic alarms, wake and snapshots; PXA-023 | Hardware oscillator precision, asynchronous writes, full alarm edge cases, suspend/resume policy, clock jumps, trim-delete timing and warm-reset callback phase (PXA-056) |
| Interrupt controller, chapter 25 | Source and CP6/MMIO entry points reviewed | Priority ordering, masks, IRQ/FIQ routing, all 40 sources, CP6 access, sleep/wake and restored pending levels |
| GPIO/keypad/PWM, chapters 18, 23 and 24 | PWM restore; GPIO hold/receiver separation, all banks, nested callbacks, wake routing, held keypad column levels and both Palm matrix inputs; PXA-020–022/028/029/032/049–052 | Complete package/dedicated-pin masks, alternate functions and electrical/special pad modes, PWM waveforms, keypad debounce, automatic scan/rotary timing and remaining interrupts |
| SSP/UART/I2C, chapters 8–10 | SSP widths, trailing DMA and restored EOR descriptor chains on all three ports, request routing and ROR; UART DMA, receiver timeouts, delayed watermark/EOR grants, unmaskable FIFO-error interrupts, ordinary receive-head line-error acknowledgement, overrun and pending/acknowledged snapshot states; PXA-011–014/044/045 | All register bits, enable/disable, clocking, FIFO levels, remaining error/interrupt and DMA modes, physical serial timing, break and flow/baud control; power-I2C and attached Palm peripherals |
| AC97/I2S, chapters 13–14 | I2S TX threshold PXA-015; AC97 request gating, receive EOC, status and restore PXA-041/042; both ROMs' native WAV playback, active restore, Sleep/wake, saved-Sleep restore and reset; host mute/backpressure clock repair PXA-043 | Old Zire audio-state origin; browser host-pacing stress, asynchronous/concurrent audio and entry into sleep with active DMA, complete reset/shutdown and FIFO/status/interrupt/DMA behavior, rates, sample ordering, codec link and microphone |
| LCD controller, chapter 7 | Integration and state path reviewed | Pixel formats, palette, overlays, DMA descriptors/branching, interrupts, timing, frame buffer and snapshot |
| MMC/SDIO, chapter 15 | DMA request deassertion and stale snapshot repair; SDSC CSD/OCR/addressing; recovered Zire FAT12/16 VFS writes, reads and remount, FAT16 with host audio on/off; TX FAT16 VFS write/read and remount after readiness/dialog handling; PXA-035/037 | Origin/recovery of old saved audio stall; native-only UI injection, other command/response and data paths, FIFO/DMA behavior, card states/errors, SDIO, formats/capacities, browser hotplug and restore |
| USB client/host and OTG, chapters 12 and 20 | UDC register snapshots and guest-safe FIFO fallback; host model absent; PXA-024/026 | Endpoint control/data, setup/packets, interrupts, DMA and transport; USB host/OTG functionality and policy |
| Camera/Quick Capture, chapter 27 | Active frame and sensor snapshots, scheduled frame continuation | Formats, FIFO, frame timing, sensor control/I2C, DMA, errors/interrupts and real camera integration |
| Memory controller/internal SRAM, chapters 4 and 6 | IMC register snapshot and memory-controller source | Reset values/masks, chip selects and remapping, SRAM retention, timing and sleep behavior |
| FICP, Memory Stick, USIM, MSL, chapters 11, 16, 17 and 19 | No models registered in PXA270 construction; PXA-026 | Determine board relevance and supported scope; add register/device tests for any supported feature |
| JTAG/debug, chapter 26 | ID distinction and CP14 stubs reviewed | Debug registers, breakpoints and JTAG protocol; define supported scope |
| Physical boards and cycle accuracy | Palm TX/Zire 72 cold boots, initialized-ROM regressions and physical-key sleep/wake tested; PXA-039 | Investigate intermittent Zire/TX drag; verify actual chip stepping, clock and remaining pin wiring, real hardware traces and timing; emulator counts instructions rather than modeling the XScale pipeline cycle by cycle |
| Persistence and injected calls | CPU WMMX, PWM and PXA270 peripheral omissions; UART acknowledged/pending errors and version-2 compatibility; sleeping PI/SRAM state, AC97 DMA, physical GPIO holds, RDH origin, timed reset/fault/IRQ state and old sleeping GPIO import; PXA-019–021/045/047/049/054–055 | Full snapshot round-trips at remaining active I/O boundaries, all IRQ/DMA line restoration, unrecoverable pin history in older awake states, other old versions, injected-call preservation and reset interaction |
| Errata | Correct Intel specification update identified | Check every applicable C0 erratum against the intended emulation policy and document workarounds |

Suggested repair order: prevent host hangs/crashes and fix MMU permissions; correct
CPU flags, identification and alignment; repair state persistence; fix DMA, UART,
SSP, timer and RTC behavior; then complete the remaining peripheral and hardware
coverage. For each repair, turn the relevant diagnostic into an assertion-based
regression test and rerun the existing suite. A complete accuracy claim requires
closing the ledger, the processor-specific Wireless MMX reference gap, and the
hardware/stepping checks above.
