# Optional board media

Media is a build-time extension to the core Muse endpoint. It does not change
the default core's dependency or capability scope. The board backend targets
BL618DGDK, an EK79007-WKS70WSV114 1024x600 display and a JY6316 audio board.

The BL616CL AVE V10 backend uses ST7796 DBI (320x480) and ES8388.
See [BL616CL.md](BL616CL.md) for its profile and shared BOOT/DC pin handling.

## BL618DGDK wiring

Connect audio board J4 to main board J13 and the speaker to audio board J1.
Fit main board J2 (DPI_SEL); leave main board J4 (IO610_SEL) open. Keep J8 and
J10 connected to the Wi-Fi and BLE antennas. BOOT uses active-high GPIO33.
The display uses the board's DSI connection. Follow the actual board schematic;
do not substitute another pin mapping to work around missing jumpers.

The backend configures the codec, BCLK-based audio clock, I2S startup/reset,
microphone slot and speaker PA. Default speaker volume is 70. Playback and
recording are half duplex; this port has no echo cancellation or wake word.

## Profiles

| Defconfig | Features |
| --- | --- |
| defconfig | Core pairing, networking, cloud and device.health |
| configs/media.defconfig | Display, audio, voice upload and replies |
| configs/media-tts.defconfig | Media plus computer TTS and speech-following pages |
| configs/bl616cl-ave-core.defconfig | BL616CL AVE V10 core with SW1 confirmation |
| configs/bl616cl-ave-media.defconfig | BL616CL AVE V10 ST7796, ES8388 and voice |
| configs/bl616cl-ave-media-tts.defconfig | BL616CL AVE V10 media plus computer TTS |

MUSE_MEDIA enables the hardware bundle. MUSE_LOCAL_TTS adds computer-hosted
speech synthesis and the corresponding commands.

```sh
make CHIP=bl618dg BOARD=bl618dgdk CPU_ID=ap CPU_MODEL=b0 \
  DEFCONFIG=configs/media-tts.defconfig BUILD_DIR=build_media_tts \
  COEX_DUAL_ANT_VALIDATION=ON BL_SDK_BASE=/path/to/bouffalo_sdk \
  CROSS_COMPILE=/path/to/riscv64-zephyr-elf-
python3 tools/validate_media_build.py --build-dir build_media_tts
```

Use separate build directories for each profile. The image must fit the board's
2 MiB application slot. The artifact checker verifies shared source paths
in the Muse checkout, board selection, CLI symbols
and agreement between the application and the SDK board RF topology.

## Interaction

Available capability schemas are defined in components/muse/muse_media_commands.c
and register only enabled features. Display supports text, image URLs and mode
selection. Image and audio URLs use HTTPS. Audio supports volume, playback,
status and stop. Voice exposes status, cancellation and optional speech through
an owner-configured HTTPS TTS service.

Recording requires a dedicated physical push-to-talk switch. BOOT (SW1 on
AVE V10) is reserved for pairing. Capture is disabled until a separate GPIO
is configured.

With power disconnected, wire a normally open momentary switch between a
free GPIO and GND. The following active-low connections were tested with
the media and Home Link features enabled:

| Board | Switch connection | Configuration in `private_config.h` |
| --- | --- | --- |
| BL618DG-DK (dual antenna) | GPIO0 to GND | `#define MUSE_PTT_GPIO 0` |
| BL616CL AVE V10 | U2 pin 18 (GPIO9) to GND | `#define MUSE_PTT_GPIO 9` |

On AVE V10, GPIO9 is the microSD clock (SDIO_CLK) and has a 10 kΩ pull-up
at R10. The tested connection uses a wire soldered to U2 pin 18. Keep the
SD host disabled with this switch connected. Remove the switch before
using microSD. GPIO9 is independent of the H1 camera/Ethernet selector.

For other wiring, check the board schematic and set `MUSE_PTT_GPIO` to an
unused pin. The input defaults to active-low with a pull-up. For an active-high
switch with a pull-down, set `MUSE_PTT_ACTIVE_LOW` to 0. Rebuild and flash
after changing the pin. Hold the switch, wait for the recording prompt,
then speak. Release it to send. Capture ends automatically after 15 seconds.

Pairing confirmation takes precedence. A new voice action interrupts the
old turn and playback. The dashboard clock displays UTC. Cloud text replies
appear on screen. Automatic speech additionally requires the computer service.
A queued operation is not a completed playback or a complete cloud response.
Reply text follows the shared `protocols/test-vectors/reply-text-v1.json`
contract: canonical assistant IDs identify the same reply, transcript text
excludes commentary blocks, and an authoritative empty reply removes its text.

Voice upload owns an immutable 8 kHz PCM16 snapshot (at most 240,000 bytes).
The session worker generates the 16 kHz mono WAV in 3,072-byte chunks before
Base64 encoding, retaining the same interpolation and wire format without a
second full WAV allocation. Capture/replay storage remains independent, so a
later recording cannot overwrite a pending upload. Snapshots are erased and
released on upload completion, cancellation or session loss.

Application BLE reassembly, saved credentials and voice reply buffers reside
in PSRAM and are explicitly cleared before their workers start. The cloud
control stream also allocates its reassembly buffer from PSRAM. SDK radio,
HCI, DMA buffers and hardware-required task resources retain their original
placement. Artifact validation checks the migrated static buffer addresses
against the actual linked PSRAM section bounds.

BL616CL also routes Mbed TLS allocations of 4 KiB or larger to cache-aligned,
zeroed PSRAM through the project's TLS configuration hook. Smaller TLS
allocations keep the SDK allocator policy. Large allocations fail cleanly if
PSRAM is exhausted rather than consuming the internal heap needed by RTOS
and radio resources. BL618DG retains its existing TLS allocation policy.

## Reply pages and speech

The display retains the complete UTF-8 reply and computes pages from font
metrics and newlines. The board sends page_breaks as increasing UTF-8 byte
offsets, excluding the final text length. Each service response carries a
zero-based page. Short phrases are grouped without crossing page boundaries.
The board changes pages when submitting that segment for playback, not during
prefetch. New display scenes supersede stale updates. The last page remains
after playback. This is page-level synchronization, not word highlighting.
Independent display.show_text remains a single-page operation.

TTS defaults are speed 0.85, sentence pause 0.35 seconds, comma/colon pause 0.2
seconds and dash pause 0.28 seconds. Numeric ranges, decimal numbers and time
expressions are preserved. See [tools/TTS_SERVICE.md](tools/TTS_SERVICE.md).

## Checks

```sh
python3 -m unittest discover -s tools/tests -v
python3 tools/validate_control_encoding.py --profile core
python3 tools/validate_control_encoding.py --profile media
python3 tools/validate_control_encoding.py --profile tts
```

These are reusable checks, not device acceptance claims. Hardware verification
should cover App pairing, voice recording, reply display, speech and long-reply
pages for the selected configuration. Keep run reports and recordings local.
