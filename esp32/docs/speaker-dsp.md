<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# Speaker DSP and five-band equalizer

This guide describes the speaker signal processing and the five-band equalizer
implemented in [`muse_spk_dsp.c`](../components/muse/muse_spk_dsp.c), how the
settings reach the playback paths, and how to validate the behavior. The
diagrams below are conceptual illustrations, not measured acoustic-response
plots.

## Signal paths

The shared DSP engine supports a speech chain and a separate equalizer path.
Board settings determine which paths are enabled; if both are enabled, they
run in sequence.

```mermaid
flowchart LR
    A["Mono PCM"] --> H["Speech chain: optional high-pass and EQ"]
    H --> C["Compressor and makeup gain"]
    C --> L["Look-ahead limiter and final clamp"]
    L --> O["Next playback stage"]
```

```mermaid
flowchart LR
    A["Mono PCM or speech-chain output"] --> E["Five peaking EQ bands"]
    E --> B["Extra boost"]
    B --> L["Peak limiter and final clamp"]
    L --> O["Speaker output"]
```

The standalone equalizer path disables the high-pass and compressor. It applies
the five user-configurable bands and **Extra boost**, then uses the peak
limiter. This lets a board enable equalization for the device speaker and
streamed audio without forcing the speech compressor onto the stream.

Each band is a digital peaking biquad centered at its listed frequency. The
filters are applied in sequence to each PCM sample; they are not hard
frequency cutoffs. Their response overlaps, so changing one band can affect a
range around its center.

```text
Example response: one band boosted, all others flat (conceptual)

Gain
 +6 dB                         .-''''-.
   0 dB  --------------------'          '--------------------
                              center frequency
         100 Hz   300 Hz    1 kHz       3 kHz          6 kHz
```

## Equalizer controls

The **Equalizer** page is available on boards that set
`muse_board_t.speaker_equalizer`. The M5Stack CoreS3 Lite profile enables it.

| Control | Center / range | Effect |
| --- | --- | --- |
| 100 Hz | −6 to +6 dB | Adjusts low bass |
| 300 Hz | −6 to +6 dB | Adjusts bass and lower mids |
| 1 kHz | −6 to +6 dB | Adjusts midrange |
| 3 kHz | −6 to +6 dB | Adjusts upper mids / presence |
| 6 kHz | −6 to +6 dB | Adjusts treble |
| Extra boost | 0 to 32 dB | Adds overall digital gain before the limiter |

The per-band filters use Q = 0.85, giving broad overlapping adjustments rather
than narrow notches. At 0 dB for every band and 0 dB Extra boost, the equalizer
does not intentionally change the tone or add gain; the limiter can still
reduce samples that exceed its ceiling.

Extra boost can make quiet material louder, but it can also drive the speaker
or amplifier into acoustic or analog distortion. The digital limiter prevents
the processed PCM from exceeding its configured digital ceiling; it does not
guarantee that the physical speaker is distortion-free or protected at every
volume. Start at low volume and make small adjustments.

## Runtime and persistence

While a slider is being moved, the value is previewed in RAM. Releasing it
saves the setting to NVS in namespace `muse_spk`, key `eq`. **Reset EQ** sets
all five bands and Extra boost to zero and saves the result. Invalid values or
an unsupported blob version are rejected; the firmware falls back to default
settings if the stored blob cannot be decoded.

The EQ and limiter state carries across audio frames to avoid discontinuities.
The playback paths reset that state when the audio chain is reset or has been
idle. The DSP processes mono `int16` PCM in place.

## Host tests

From the repository root, run the focused host suite:

```sh
python3 esp32/tests/test_muse_spk_dsp.py
```

Or, from `esp32/`, run the module:

```sh
python3 tests/test_muse_spk_dsp.py
```

The test module compiles native C harnesses with the host compiler (`cc` by
default; set `CC` to select another compiler). It does not need a connected
board or ESP-IDF. The EQ cases check that a selected band changes its test tone,
that all five bands respond independently, that the limiter holds the digital
peak ceiling, and that settings range checks and NVS blob encoding/decoding
work. The other cases cover the speech chain, its volume map, a mid-stream
retune, and barge-in pause/resume wiring. These are signal-level and
integration checks, not measurements of a physical speaker.

## Hardware review checklist

For a listening check, build and flash the CoreS3 Lite profile using the
ESP32 board helper (see [`AGENTS.md`](../AGENTS.md) for toolchain setup):

```sh
cd esp32
tools/muse/board.sh build cores3lite
tools/muse/board.sh flash cores3lite
```

Then:

1. Open **Equalizer** on the device and begin with volume low, all bands at
   0 dB, and Extra boost at 0 dB.
2. Play the same short audio sample or speech passage for each comparison.
   Change one band at a time, first by a small amount, then return it to 0 dB.
3. If desired, test Extra boost separately and increase it gradually. Stop if
   the speaker sounds rough, rattles, or distorts; a digital peak limiter is
   not a substitute for safe acoustic levels.
4. Release a slider, restart the device, and confirm the saved values remain.
   Use **Reset EQ** to restore flat settings.
5. When reporting results, include the board revision, firmware commit, slider
   values, playback source, and steps to reproduce. Listening results depend
   on the speaker, enclosure, volume, and source material.

For code review, start with the DSP implementation and configuration in
[`muse_spk_dsp.c`](../components/muse/muse_spk_dsp.c) and
[`muse_spk_dsp.h`](../components/muse/muse_spk_dsp.h), the UI in
[`muse_settings_ui.c`](../components/muse/muse_settings_ui.c), and the host
tests in [`test_muse_spk_dsp.py`](../tests/test_muse_spk_dsp.py).
