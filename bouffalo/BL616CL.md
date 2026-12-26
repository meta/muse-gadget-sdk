# BL616CL target

## Scope

The BL616CL port is a core Muse endpoint based on the `bl616cl_ave_v10` board in the
Bouffalo SDK. It includes BLE community pairing, Wi-Fi provisioning, cloud
registration, Noise transport, reconnect handling and `device.health`.

The default core profile excludes media. The optional AVE V10 media profile
uses an ST7796 320x480 DBI Type B display and the board's ES8388 codec. Shared
text rendering, voice upload, reply paging and optional computer TTS are reused
through a separate board backend; no BL618DG DSI or JY6316 driver is selected.

## Target-specific choices

- RF parameters are initialized with the SDK `rfparam_init()` entry point.
  The BL618DG-specific RF preparation adapter is not used.
- The SDK combo RF path is used. `COEX_DUAL_ANT_VALIDATION` must remain `OFF`.
- The SDK `m2s1` Bluetooth controller library is selected.
- The SDK default BL616CL memory and linker layout is retained. BL618DG PSRAM
  sizing and AP/NP settings are not copied to this target.
- The AVE V10 profile enables SW1 (BOOT), active-high GPIO36, as the
  physical pairing input. The BL616CL-AVB-10 schematic connects SW1 to 3.3 V
  through R14 and pulls BOOT down through R29. SW2 is reset. Release SW1
  after a pairing prompt, then press it to confirm. The generic BL616CLDK
  profile keeps confirmation disabled until its own wiring is verified.
- Remove the U19 DTR-to-BOOT jumper when using SW1 for confirmation while
  a USB UART monitor is open. Otherwise the CH343 DTR output can hold BOOT
  high or oppose a physical press. Keep U18 for automatic reset; reinstall
  U19 only when automatic download entry is needed.
- Registration identity uses platform `bl616cl`, the selected SDK board name
  as its model, firmware version `0.1.0-bl616cl`, and a BL616CL registration ID.

## Build and artifact validation

From `bouffalo/`, run:

```sh
make CHIP=bl616cl BOARD=bl616cl_ave_v10 \
  DEFCONFIG=configs/bl616cl-ave-core.defconfig BUILD_DIR=build_bl616cl_core \
  COEX_DUAL_ANT_VALIDATION=OFF \
  BL_SDK_BASE=/path/to/bouffalo_sdk \
  CROSS_COMPILE=/path/to/riscv64-zephyr-elf-
python3 tools/validate_core_build.py \
  --build-dir build_bl616cl_core --chip bl616cl
```

The core artifact must contain no media sources, decoder, local TTS service or
development command. Host regression tests also cover BL616CL identity and the
unconfigured pairing input behavior.

## Pairing and cloud use

Configure the Muse SDK token in ignored `private_config.h`, then add the
MAC-derived `MuseGadget` device in Muse App. Release SW1 after the confirmation
prompt and press it once to authorize pairing. Select a 2.4 GHz network and
submit its password. BL616CL does not support 5 GHz Wi-Fi.

To repeat pairing from the App's add-device flow, first disconnect the existing
device entry. Reopening add-device while that entry remains connected can
produce a device-ID-in-use message. Disconnecting the App entry does not require
erasing the board's saved credentials. Then reconnect the same advertised device
and confirm with a fresh SW1 press when prompted.

The network must provide usable DNS, time synchronization and direct access
to the Muse HTTPS/WSS services. If router DNS is unusable, set the optional
`MUSE_DNS_SERVER` in private configuration to a reachable DNS server appropriate
for that network. No personal DNS, Wi-Fi or account configuration is bundled.

After registration, `device.health` reports the BL616CL identity, uptime,
Wi-Fi state and free heap. Saved credentials allow automatic startup reconnect.
See [README.md](README.md)
for the common flashing and connection workflow.

## Optional AVE V10 media

Use `configs/bl616cl-ave-media.defconfig` with the same chip, board and toolchain
arguments as the core build. Set `MUSE_MINIMP3_ROOT` to the locked decoder
source, and use a separate build directory. Validate with
`tools/validate_media_build.py --build-dir <media-build-dir>`.

The display backend uses the SDK ST7796 DBI Type B driver and DMA channel 3;
audio uses DMA channels 0 and 1. Framebuffers and audio DMA buffers reside in
PSRAM. The SDK full-recording ring buffer is disabled because Muse consumes
capture blocks through callbacks. The 320x480 portrait layout retains the
shared font and reply pagination logic.

SW1 and the display DC signal share GPIO36. The backend leaves DC as an input
between blocking display transfers and serializes transfers with physical
button sampling. The schematic's R14 (1 kOhm) isolates the switch during output.
Keep U19 removed during normal use. Physical pairing confirmation still requires
a released button followed by a new press; display activity is not confirmation.
Hold SW1 to record and release it to upload after the device is paired and online.

The ES8388 backend uses standard stereo I2S and differential ADC inputs.
LIN2/RIN2 captures the onboard microphone; LIN1/RIN1 samples the attenuated
NS4150B speaker output as an echo reference. With the merged RX FIFO, the
microphone occupies memory slot 1 and the reference occupies memory slot 0;
memory slot numbers are not analog left/right channel names.
Stream startup explicitly enables the capture callback.
The six-bit SoC clock divider is combined with a supported ES8388 MCLK/LRCK
ratio for each stream rate; both ADC and DAC ratios are configured together.
Narrowband PCM speech (8 kHz) is interpolated to 24 kHz on playback using a
small streaming FIR filter. This applies to recording replay, WAV/MP3 playback
and TTS; recording and voice-upload formats are unchanged. Other playback rates and
the BL618DG playback policy are unchanged.

## Computer TTS profile

Use `configs/bl616cl-ave-media-tts.defconfig` for automatic spoken replies:

```sh
make CHIP=bl616cl BOARD=bl616cl_ave_v10 \
  DEFCONFIG=configs/bl616cl-ave-media-tts.defconfig \
  BUILD_DIR=build_bl616cl_media_tts COEX_DUAL_ANT_VALIDATION=OFF \
  BL_SDK_BASE=/path/to/bouffalo_sdk \
  CROSS_COMPILE=/path/to/riscv64-zephyr-elf-
python3 tools/validate_media_build.py --build-dir build_bl616cl_media_tts
```

Start the computer service using [tools/TTS_SERVICE.md](tools/TTS_SERVICE.md).
Configure its board-reachable URL with the `muse_tts_config <url> 1` UART
command or the advertised `voice.configure_tts` command. Keep the computer
service running while using automatic speech. Hold SW1 to record, speak after
the prompt and release to upload; recording ends automatically at 15 seconds.
Associated text replies appear on screen, and TTS segments advance reply pages
as playback begins. Screen output can work without the computer service.

See [MEDIA.md](MEDIA.md) for capability scope and bounded-memory upload.

## RAM policy

The SDK linker layout uses 4 MiB PSRAM for runtime code, constants, application
buffers and task stacks. BLE application reassembly and saved credentials use
explicitly initialized PSRAM storage. Cloud session workspaces and control
buffers also use PSRAM. BL616CL TLS allocations of at least 4 KiB explicitly
request cache-aligned, zeroed PSRAM; smaller allocations retain the SDK policy.
RTOS, radio and other internal-only resources still need OCRAM headroom.

Use `muse_status` for free OCRAM/PSRAM and `mm_info` for allocated/free totals
and the largest contiguous block. Total free heap alone does not describe
whether a large internal allocation can succeed. Runtime logs, measurements
and hardware acceptance records belong in ignored local documentation.
