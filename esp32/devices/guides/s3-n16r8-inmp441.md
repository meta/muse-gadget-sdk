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
# Muse voice gadget (ESP32-S3 N16R8 + INMP441)

A microphone-only device for talking to Muse, with no screen and no
speaker: an ESP32-S3-WROOM-1 N16R8 dev board with an INMP441 I2S
microphone module wired on, running the Muse Gadget SDK firmware. Muse
uses it through the commands it lists.

It wakes on "Hey Muse" and replies as text only.


## What it can do

- People talk to Muse from it: saying "Hey Muse" starts a voice note
  that ends with the speech, or holding the BOOT button records one,
  sent on release. Muse answers in the Muse app as text; the gadget
  itself cannot play a spoken reply.
- If it lists `device.discover`, it's a bridge to the home network. The
  scan runs from the gadget and takes up to about 90 seconds: work from
  the last result rather than starting another. Muse can reach the
  devices it finds through the gadget's network tunnel.
- If it lists `ble.*` commands, it can scan for and talk to nearby
  Bluetooth LE devices: one at a time, and only devices the user means.

## Status light

The single onboard RGB LED.

| Colour | Meaning |
|---|---|
| Orange, breathing | Waiting for setup in the Muse app |
| Blue, breathing | Press BOOT to confirm pairing |
| Blue | Joining Wi-Fi and connecting to Muse |
| Green | Connected |
| Blue, amber or purple, moving | A voice note and its reply |
| Yellow, blinking | Reconnecting |
| Red, blinking | Error |
| Purple | Not paired |

## Recovery

- Holding BOOT for 5 seconds (when no voice turn can run) forgets its
  pairing and Wi-Fi; set it up again in the Muse app.

## Limits

- It has no screen, no speaker and no shell or files Muse can reach: it
  does only what its listed commands say.
