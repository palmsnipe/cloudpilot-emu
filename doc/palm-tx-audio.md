# Palm TX audio investigation

## Current behavior

Palm OS system sounds work through the emulator's synthesized tone path, but streamed audio on a
Palm TX does not yet reach the emulated WM9712 codec. Pocket Tunes can open and decode an MP3, but
playback remains at 0:00 and no nonzero PCM samples enter the host audio queue.

## Verified stream path

Tracing the Palm OS sound calls and the 68K callback bridge established the following:

- Pocket Tunes creates a stereo, 44.1 kHz, little-endian, signed 16-bit output stream.
- The requested callback buffer contains 4096 frames.
- `SndStreamStart` returns success.
- Palm OS invokes the callback four times during stream prefill.
- Every callback returns success, and the amount of nonzero decoded PCM increases on each call.

The MP3 decoder and the 68K-to-ARM callback bridge are therefore working. The failure is after
software prefill, in the path that should consume those buffers and program AC97 DMA.

## Hardware state after prefill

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

## Codec completion experiment

Recognized WM9712 register reads report success, but recognized register writes currently update
the codec model and return `false`. As a result, the PXA controller never sets `GSR.CDONE` for those
writes. In addition, the controller currently asserts its interrupt for `SDONE` and `CDONE`
regardless of the corresponding `GCR` enable bits.

An experiment that returned success for codec writes and gated completion interrupts with `GCR`
changed Pocket Tunes from stopped to apparently playing. It was not a valid fix:

- no PCM DMA was started;
- the playback position still did not advance;
- a fresh Palm TX boot reached touchscreen calibration, but pen input no longer completed
  calibration.

The experiment was removed. It proves that codec completion affects the real Palm audio path, but
completion timing and the boot-time WM9712 transaction protocol must be emulated together. Do not
commit the isolated `regW -> true` change.

The PXA27x controller has known slot-12 errata around `SDONE` and `CDONE`. Linux uses a hybrid
interrupt/timeout protocol and performs a second codec read after completion because that read
starts another AC-Link cycle. That behavior is a useful reference when implementing the controller
transaction state machine:

- [Linux PXA2xx AC97 transaction implementation](https://codebrowser.dev/linux/linux/sound/arm/pxa2xx-ac97-lib.c.html)
- [Linux PXA2xx AC97 register definitions](https://android.googlesource.com/kernel/common/+/refs/tags/android15-6.6.100_r00/sound/arm/pxa2xx-ac97-regs.h)

## Recommended next steps

1. Model codec reads and writes as pending AC-Link transactions instead of setting completion in
   the same MMIO access.
2. Verify the two-read codec protocol and clear/enable behavior of `GSR.SDONE`, `GSR.CDONE`, and
   `CAR.CAIP` against both Palm TX boot and touchscreen calibration.
3. Trace the AudioExt initialization after a fresh successful boot and confirm that it programs
   `POCR`, DMA request 12, and an audio descriptor chain.
4. Re-run the Pocket Tunes test and require all of the following before accepting the change:
   advancing playback time, repeated stream callbacks after prefill, nonzero DMA source data,
   nonzero WM9712 PCM samples, and working touchscreen input after a cold boot.

Saved test assets and sessions live outside the repository under
`palm-dev/.local/palmtx-mp3-test`. They must not be committed because they include Palm ROM state
and third-party audio.
