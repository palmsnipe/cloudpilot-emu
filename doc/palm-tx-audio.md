# Palm TX audio investigation

## Current behavior

Palm OS system sounds and streamed audio both reach the host audio queue. Pocket Tunes decodes an
MP3, feeds Palm's mixer, advances its playback position, and produces nonzero PCM through the TX's
real ping-pong AC97 DMA path.

Sessions saved before working codec completion may contain a stopped audio driver. Reset the Palm
once after loading such a session so Palm OS initializes the codec and DMA with the corrected
hardware state.

The PXA270 audit reproduced this on a Zire 72 session too: the card's FAT
reads finished, but the insertion notification's synchronous `SndPlayResource`
call blocked in the sound HAL. A reset and completion of setup on a private
copy recovered mounting in the production emulator. The original FAT16 card
then passed guest VFS write/read and remount checks with nonzero PCM capture;
a guest-formatted card also passed with host audio disabled. This is a
recovery for the tested saved state, not a transparent migration or a complete
explanation of how its audio driver originally became stuck. See
[PXA-037](pxa270-accuracy-audit.md#pxa-037--sd-insertion-exposes-a-stalled-native-sound-driver-in-a-saved-zire-session)
and `scripts/uarm-sd-regression.py`. The diagnostic silent sound bypass was
discarded.

`scripts/uarm-audio-transition-regression.py` exercises `SndPlayResource`
directly using a synthetic four-second PCM WAV. It verifies actual native
PCM and call completion across an active snapshot, a physical power request,
Sleep/wake, a saved Sleep-state restore, and a reset during playback. The
fresh Zire and TX controls pass after their ROM's setup/dialog screens are
completed; both saved power-manager states confirm Sleep mode 3. The synchronous waveform
finishes before the ROM honors power-off, so this does not test entry into
Sleep with DMA still active. The legacy Zire session also stalls on this
standalone waveform without inserting a card. See PXA-037 for exact commands,
results and remaining limits.

PXA270 host mute and audio backpressure now leave the guest codec/DMA clock
running. The native frontend paces the whole emulator while its audio queue
drains. This fixes a four-second native waveform taking about twelve guest
seconds when muted, and prevents host backpressure from independently
stopping DMA. The transition test checks muted native-call timing too; see
PXA-043 for the regression and the scope of this clock repair.

## System sounds

Zire 72 and TX `SndPlaySystemSound` calls are handled without entering the ROM sound routine that
can block pen tracking. The emulator reads the requested `wave` resource from the running Palm OS
device, decodes its PCM, and mixes it with application audio. This uses the original sound data
from each supplied ROM rather than shipping copies or substituting synthesized beeps. Samples are
resampled to the host output rate and scaled using Palm OS's separate system and alarm volume
preferences. A zero preference mutes the corresponding sound.

The tested Zire 72 and TX ROMs have no alarm WAV resource. They fall back to the same sequence of
frequencies and pauses produced by their ROM sound routine. Both ROMs were measured at 186 ticks on
their 100 Hz clocks. This tone is synthesized, so its timbre is not a recording of the physical
speaker. Ordinary sounds return immediately; `sndAlarm`
delays the calling Palm OS task for the sound's duration while the emulator continues to run.
Turning host audio off stops a pending sound without changing the guest's alarm timing. An
in-progress sound is included in new savestates; older WM9712 savestates remain loadable.

Palm's low-level `HALSoundPlay` and `HALSoundOff` calls are also mixed into the codec output. This
restores simple tone commands and the monophonic MIDI fallback used by Palm OS for alarm melodies;
Palm OS continues to sequence the notes and select their amplitude. The low-level path is
independent of the system-alarm sequencer and of streamed PCM. The
[rePalm audio notes](https://dmitry.gr/?proj=27.+rePalm&r=05.Projects) describe the low-level tone
interface and Palm OS's MIDI fallback.

## Repeatable device regression

`scripts/uarm-device-regression.py` builds a small 68K probe with Palm Toolchain and runs it against
an initialized, user-supplied Zire 72 or TX session. It checks the two Palm volume preferences,
mute, the PCM output against each ROM sound resource, synchronous and muted alarm timing, delivery
and playback of a scheduled Palm OS alarm, both pitches of a MIDI melody, tap and drag coordinates
(including live movement and a tap during a ROM sound), TX landscape input, an alarm saved and
restored mid-playback, and execution with host audio disabled. For example:

```sh
python3 scripts/uarm-device-regression.py --device tx --session /path/to/initialized.session \
  --toolchain-root /path/to/palm-toolchain
```

Use `--initial-tap X Y` if the supplied session starts in a dialog that must be dismissed before
installing the probe. The session is not overwritten. The private output directory printed by the
script contains a snapshot with the supplied ROM and RAM, plus exported guest databases; it must
not be committed or shared.

After building the WebAssembly module, either device can also be checked against the optimized
browser module using the same probe:

```sh
python3 scripts/uarm-wasm-regression.py --device zire72 --session /path/to/initialized-zire72.session \
  --toolchain-root /path/to/palm-toolchain --initial-tap 55 282
```

Omit `--initial-tap` if no dialog needs to be dismissed. This test runs the browser module in a
browser-like JavaScript environment, then compares the captured audio to the ROM resources and
checks preferences, alarm timing, MIDI, and touch, including TX landscape rotation. Its output
contains private guest databases and ROM audio. Use `--device tx` and a TX session for the other
device.

The browser regression additionally imports the ROM and session through the web app, checks the
audio worklet and host mute, reloads the session, and sends mouse and touch gestures through the canvas.
From the repository root, build the debug PWA and run, for example:

```sh
(cd web && ./node_modules/.bin/ng build --configuration=ci)
python3 scripts/uarm-browser-regression.py --device tx --rom /path/to/tx-nor.bin \
  --session /path/to/initialized-tx.session --toolchain-root /path/to/palm-toolchain \
  --chrome /path/to/chrome --initial-tap 35 306
```

The initial tap is only needed for a session that opens with a dialog. The test uses a temporary
browser profile and its private output contains a guest database backup; do not share it.

## Verified stream path

Tracing the Palm OS sound calls and the 68K callback bridge established the following:

- Pocket Tunes creates a stereo, 44.1 kHz, little-endian, signed 16-bit output stream.
- The requested callback buffer contains 4096 frames.
- `SndStreamStart` returns success.
- Palm OS invokes the callback four times during stream prefill.
- Every callback returns success, and the amount of nonzero decoded PCM increases on each call.

This established that the original failure was after software prefill, in the path that should
consume those buffers and program AC97 DMA.

## Palm audio driver handoff

Reverse engineering the Palm TX AudioExt and HAL code located the missing handoff:

- `HALSoundWrite` copies PCM into a Palm-owned ring buffer and signals its data semaphore.
- The mixer task waits in the low-level audio driver before mixing that ring into one of two
  4096-byte DMA buffers.
- DMA request 12 (`AC97_AUDIO_TX`) is mapped to channel 0.
- DMA completion callback `0x20096f74` releases the semaphore that lets the mixer reuse a buffer.
- The mixer then submits the other ping-pong buffer and repeats.

Before codec completion was fixed, the third `HALSoundWrite` blocked because the mixer never
consumed the ring. A direct host-audio bridge confirmed the PCM and pacing, but blocked the entire
emulated CPU while the host queue was full, so it was rejected and removed.

## Historical hardware state after prefill

After the fourth callback:

- DMA request 12 (`AC97_AUDIO_TX`) is mapped to DMA channel 0.
- DMA channel 0 is stopped with `RASIntr` and `REQPEND` set.
- Its last descriptor copied a 4096-byte silence buffer to the PCM FIFO and then stopped.
- The DMA source buffer remains all zeroes; the decoded callback PCM was not copied into it.
- `POCR` is zero, so PCM output service/interrupt handling is not enabled.
- `GCR` contains only `COLD_RST`.
- The codec continues to receive zero samples from the empty PCM FIFO.

This shows that the existing AC97 FIFO and host audio queue are downstream of the blocker. Changing
sample conversion or the SDL audio driver cannot fix this state.

## Codec completion and power-status fix

Recognized WM9712 register reads reported success, but recognized register writes updated the codec
model and returned `false`. As a result, the PXA controller never set `GSR.CDONE` for those writes.
The controller also asserted its interrupt for `SDONE` and `CDONE` regardless of the corresponding
`GCR` enable bits.

Correct codec transaction completion requires three controller/codec behaviors:

- recognized WM9712 writes report successful completion;
- `SDONE` and `CDONE` assert the AC97 interrupt only when their `GCR` enables are set;
- `DIGI_RES` returns the digitizer conversion produced by the current access rather than the
  preceding codec transaction.

The combination initially left a fresh or SD-triggered warm boot on a blank screen. An exact build
of the pre-completion commit resumed the same session and card normally, confirming that this was
an AC97 regression rather than an SD/PACE mount failure.

AC97 transaction tracing showed Palm repeatedly reading WM9712 register `0x26`. The emulator stored
and returned that register as an ordinary writable value, but its low nibble is read-only status:
`REF`, `ANL`, `DAC`, and `ADC` report whether their corresponding power domains are ready. Palm had
successfully powered the codec, then waited forever for status bits that the emulator never
generated.

The fix stores only the writable `PR6..PR0` controls and derives the four ready flags as the inverse
of `PR2`, `PR3`, `PR1`, and `PR0`, as specified by the WM9712 datasheet. With valid power status,
Palm completes audio initialization, the SD/PACE mount completes, and touchscreen input remains
functional.

Two follow-up transaction models were also rejected:

- completing the transaction on the next emulated PCM tick caused stale touchscreen coordinates;
- completing it on the next AC97 MMIO access still broke touchscreen calibration.

The PXA27x controller has known slot-12 errata around `SDONE` and `CDONE`. Linux uses a hybrid
interrupt/timeout protocol and performs a second codec read after completion because that read
starts another AC-Link cycle. That behavior is a useful reference when implementing the controller
transaction state machine:

- [Linux PXA2xx AC97 transaction implementation](https://codebrowser.dev/linux/linux/sound/arm/pxa2xx-ac97-lib.c.html)
- [Linux PXA2xx AC97 register definitions](https://android.googlesource.com/kernel/common/+/refs/tags/android15-6.6.100_r00/sound/arm/pxa2xx-ac97-regs.h)

## Final verification

The accepted implementation was tested from a launcher session that performs the TX SD-card warm
boot, rather than from a session containing previously initialized audio state:

- the card mounted and PACE acceleration was restored after MMC became idle;
- a command-generated tap left Date & Time preferences, proving touchscreen input still worked;
- channel 0 alternated the two 4096-byte AC97 output buffers and delivered completion interrupts;
- Pocket Tunes repeatedly invoked `HALSoundWrite` with decoded buffers containing nonzero PCM;
- nonzero samples reached the WM9712 output callback and host audio queue;
- Pocket Tunes advanced from `0:00` to `0:11`.

The WM9712 power/status definitions were checked against the
[WM9712L datasheet](https://www.mouser.com/datasheet/2/76/WM9712L_v4.6-1142166.pdf).

Saved test assets and sessions live outside the repository under
`palm-dev/.local/palmtx-mp3-test`. They must not be committed because they include Palm ROM state
and third-party audio.
