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

# Seeed reSpeaker Lite with XIAO ESP32-S3 (experimental)

This profile adds an RGB status LED and push-to-talk voice notes. Hold the
XIAO BOOT button, speak, then release; replies appear as text in the Muse app.
It uses the XMOS-processed microphone channel over 16 or 48 kHz I2S.

## Before flashing

Use the reSpeaker Lite with an attached XIAO ESP32-S3, 8 MB flash and 8 MB
octal PSRAM. Attach the XIAO's external antenna and use 2.4 GHz Wi-Fi.

Use Seeed's I2S image on the XMOS. The default is still **16 kHz I2S
v1.0.9**. For the **48 kHz I2S** variant (USB name `ReSpeaker Lite(48K)`),
set `CONFIG_RESPEAKER_LITE_I2S_48K=y` in the board overlay before a fresh
build. If a previous build exists, check the generated sdkconfig because
saved choices take precedence over defaults. The [vendor firmware list](https://github.com/respeaker/reSpeaker_Lite)
includes both rates under the same version numbers.

The XMOS supplies the clock. A mismatched rate affects pitch and duration.
At 48 kHz the driver averages three consecutive left-channel samples for
each 16 kHz mic sample and forwards stereo playback unchanged. USB-only
audio firmware is unsupported. Flashing the XIAO leaves the XMOS untouched.
See [Seeed's instructions](https://wiki.seeedstudio.com/reSpeaker_usb_v3/)
if you need to change the XMOS image.

Hardware references: [Seeed guide](https://wiki.seeedstudio.com/xiao_respeaker/),
[pinout, I2C examples and XMOS images](https://github.com/respeaker/reSpeaker_Lite),
[I2S recording example](https://wiki.seeedstudio.com/respeaker_record_and_play/).

## Build and pair

Use ESP-IDF v6.0.3. Connect USB to the **small XIAO board**, which exposes the
ESP32's USB Serial/JTAG console (`303a:1001`). From `esp32/`:

With your [SDK token](https://gadgets.muse.ai/settings/sdk-tokens) in its own
file (`../README.md`, Build), build and flash:

```sh
tools/board.sh seeed-respeaker-lite build
tools/board.sh seeed-respeaker-lite flash /dev/cu.usbmodemXXXX
```

Use the actual serial port; Linux normally exposes `/dev/ttyACM0`.
See [the flashing guide](../AGENTS.md#flash) for identification and backup steps.

In Muse, turn on **Allow community devices** (Settings > Devices > Developer mode)
and add
`MuseGadget-respeaker-XXXXXX`. Press XIAO BOOT when prompted, then finish
Wi-Fi setup. With the XIAO's silver label facing you and USB-C at the top,
BOOT is the tiny button to the right of USB-C, marked **B**; **R** is RESET.

## Controls and limitations

- Hold XIAO BOOT to record, release to send. Replies are text in the phone app;
  spoken replies require a separate TTS integration.
- The larger board's Mute button retains its hardware role. When muted,
  XIAO BOOT has its setup role: a five-second hold forgets pairing and Wi-Fi.
- The larger board's Usr button is not handled by this profile.
- XMOS initializes the codec and owns amplifier/headphone routing. The
  speaker path converts 48 kHz stereo to 16 kHz on the default image and
  passes it through unchanged on the 48 kHz image.

Tested on hardware with XMOS 1.0.9: boot, 8 MB PSRAM, microphone samples,
physical pairing confirmation, Wi-Fi, Muse connection, push-to-talk and
replies in the phone app. Speaker playback, the physical mute toggle and
setup reset have not been verified on hardware. OTA is disabled by default.
