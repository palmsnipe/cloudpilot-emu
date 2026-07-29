# Palm TX audio investigation

## Current behavior

Palm OS system sounds work through the emulator's synthesized tone path. Streamed audio reaches
Palm's software buffers, but Pocket Tunes playback remains blocked before Palm's mixer consumes
those buffers.

## Verified stream path

Tracing the Palm OS sound calls and the 68K callback bridge established the following:

- Pocket Tunes creates a stereo, 44.1 kHz, little-endian, signed 16-bit output stream.
- The requested callback buffer contains 4096 frames.
- `SndStreamStart` returns success.
- Palm OS invokes the callback four times during stream prefill.
- Every callback returns success, and the amount of nonzero decoded PCM increases on each call.

The MP3 decoder and the 68K-to-ARM callback bridge are therefore working. The failure is after
software prefill, in the path that should consume those buffers and program AC97 DMA.

## Palm audio driver handoff

Reverse engineering the Palm TX AudioExt and HAL code located the missing handoff:

- `HALSoundWrite` copies PCM into a Palm-owned ring buffer and signals its data semaphore.
- The mixer task waits in the low-level audio driver before mixing that ring into one of two
  4096-byte DMA buffers.
- DMA request 12 (`AC97_AUDIO_TX`) is mapped to channel 0.
- DMA completion callback `0x20096f74` releases the semaphore that lets the mixer reuse a buffer.
- The mixer then submits the other ping-pong buffer and repeats.

The third `HALSoundWrite` blocks because the mixer never consumes the ring. A direct host-audio
bridge confirmed the PCM and pacing, but blocked the entire emulated CPU while the host queue was
full, so it was rejected and removed.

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

Recognized WM9712 register reads reported success, but recognized register writes updated the codec
model and returned `false`. As a result, the PXA controller never set `GSR.CDONE` for those writes.
The controller also asserted its interrupt for `SDONE` and `CDONE` regardless of the corresponding
`GCR` enable bits.

An experiment that returned success for codec writes and gated completion interrupts with `GCR`
changed Pocket Tunes from stopped to apparently playing. It was not a valid fix:

- no PCM DMA was started;
- the playback position still did not advance;
- a fresh Palm TX boot reached touchscreen calibration, but pen input no longer completed
  calibration.

The isolated experiment was removed. A later experiment combined three changes:

- recognized WM9712 writes report successful completion;
- `SDONE` and `CDONE` assert the AC97 interrupt only when their `GCR` enables are set;
- `DIGI_RES` returns the digitizer conversion produced by the current access rather than the
  preceding codec transaction.

This combination booted without an SD card and was tested through repeated taps in an alert, the
launcher, Media, and Pocket Tunes. Returning successful writes without the interrupt gating or
current `DIGI_RES` value either stalled boot or left touchscreen coordinates stale.

It was still rejected: with the same saved launcher session and SD image, the pre-change emulator
resumed normally, while successful codec completion forced Palm through a reset and left the
post-boot UI blank. Delaying completion until the next AC97 controller access did not remove the
regression. Codec completion must therefore be implemented together with the reset/card-mount PACE
path, not committed in isolation.

Two follow-up transaction models were also rejected:

- completing the transaction on the next emulated PCM tick caused stale touchscreen coordinates;
- completing it on the next AC97 MMIO access still broke touchscreen calibration.

Separately gating the `CDONE` interrupt did not help. The presence of `GSR.CDONE` itself, rather
than only its IRQ timing, changes Palm's later codec handling. Any future completion implementation
must account for how Palm clears or consumes the status before enabling the write-success result.

The PXA27x controller has known slot-12 errata around `SDONE` and `CDONE`. Linux uses a hybrid
interrupt/timeout protocol and performs a second codec read after completion because that read
starts another AC-Link cycle. That behavior is a useful reference when implementing the controller
transaction state machine:

- [Linux PXA2xx AC97 transaction implementation](https://codebrowser.dev/linux/linux/sound/arm/pxa2xx-ac97-lib.c.html)
- [Linux PXA2xx AC97 register definitions](https://android.googlesource.com/kernel/common/+/refs/tags/android15-6.6.100_r00/sound/arm/pxa2xx-ac97-regs.h)

## Recommended next steps

1. Determine why successful AC-Link completion forces a Palm reset and why the TX SD-mount PACE
   suspension does not recover its UI after that reset. Require the same saved launcher session and
   SD image to resume normally before accepting the codec change.
2. Keep the completion interrupt gated by `GCR` and the current-value handling for `DIGI_RES` when
   retesting; both are required for working boot and touch without a card.
3. Re-run the Pocket Tunes test and require all of the following before accepting streamed audio:
   advancing playback time, repeated stream callbacks after prefill, nonzero DMA source data,
   nonzero WM9712 PCM samples, and working touchscreen input after a cold boot.
4. If the mixer still blocks, trace whether the first channel-0 completion reaches callback
   `0x20096f74` and signals the low-level driver's buffer semaphore.

Saved test assets and sessions live outside the repository under
`palm-dev/.local/palmtx-mp3-test`. They must not be committed because they include Palm ROM state
and third-party audio.
