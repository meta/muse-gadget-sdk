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

# M5Stack Stack-Chan (CoreS3 Edition)

![M5Stack Stack-Chan running Muse Gadget](images/m5stack-stackchan.jpg)

Full board support for the **M5Stack Stack-Chan** desktop robot, pairing the **M5Stack CoreS3** controller with the **Stack-Chan motorized pan/tilt base**.

This port brings Muse's conversational AI presence into a physical robot with expressive pan/tilt head kinematics, pitch stall protection, dynamic RGB LED animations, and battery/power-saving management.

---

## Hardware Overview

| Component | Specification |
|---|---|
| **SoC** | ESP32-S3 (Dual-core Xtensa LX7 @ 240 MHz, 2.4 GHz Wi-Fi 4, BLE 5.0) |
| **Memory** | 16 MB Quad SPI Flash, 8 MB Quad PSRAM |
| **Display** | 2.0-inch 320x240 ILI9342C IPS LCD (Capacitive Touch via FT6336U) |
| **Audio Input** | Dual ES7210 PDM Microphones |
| **Audio Output** | AW88298 1W I2S Class-D Power Amplifier + Internal Cavity Speaker |
| **Power Management** | AXP2101 PMIC + AW9523B IO Expander |
| **Battery** | 550 mAh 3.7V Lithium Battery (integrated inside the robot base) |
| **Servos** | 2x Feetech SCS0009 Serial Bus Servos (UART1 @ 1 Mbps, GPIO 6 TX / GPIO 7 RX) |
| **RGB Lighting** | 12x WS2812C RGB LEDs (controlled via PY32L020 base coprocessor at I2C `0x6F`) |

---

## Features

### 1. Expressive Head Movements & Stall Protection
The pan/tilt servos dynamically reflect Muse's conversational state while staying within M5Stack's recommended safe range (`5°–85°` vertical; `Yaw 460`, `Pitch 690`, pitch clamped to `[636, 880]`):
- **Idle (`MUSE_MODE_IDLE`):** Centers smoothly (`Yaw 460`, `Pitch 690`), settling into a natural neutral stance.
- **Listening (`MUSE_MODE_LISTENING`):** Tilts slightly upward toward the user (`Pitch +25`) with gentle nodding.
- **Thinking (`MUSE_MODE_THINKING`):** Curious tilted head posture (`Yaw ±25`, `Pitch +20 ± 12`) simulating active contemplation.
- **Speaking (`MUSE_MODE_SPEAKING`):** Conversational nodding and tilting modulated in real time by voice energy levels (`muse_state_level()`).
- **Pitch Stall Protection:** Polls SCS0009 feedback (position, load, and current) during pitch motion and dynamically tightens runtime limits if a mechanical stall is detected inside the fixed window. Every goal is clamped to that window (pitch 636–880, yaw 200–720) where it is sent.

### 2. Auto-Torque Battery Conservation
Feetech bus servos consume ~300–500 mA when holding PID position. To ensure long battery runtime and prevent servo heating:
- When the robot enters `MUSE_MODE_IDLE`, servos settle in center for ~1.4 seconds before **automatically releasing holding torque** (`scs_set_torque(false)`).
- Released servos stop drawing holding current (servo power stays on).
- Active torque instantly re-engages the moment the user initiates listening, thinking, or speaking.
- On low battery (≤ 20% or ≤ 3500 mV on battery power), servo torque is released and base LEDs turn off automatically.
- While the screen is asleep (or the robot is powering off), torque is released and the LEDs are off, and nothing is written to the servos or LEDs until it wakes.

### 3. RGB LEDs (12x WS2812C, two rows of 6)
- **Power:** the LEDs run on the CoreS3's 5 V bus. At boot the board switches it on the way M5Stack's own firmware
  does: the CoreS3's boost (`BOOST_EN`, AW9523 P1_7) first, then its switch onto the M-Bus 5 V (`BUS_OUT_EN`, P0_1),
  precharged with eight short pulses. The AXP2101's DCDC under-voltage power-off is held off meanwhile and, unlike
  M5Stack's script, put back on after (to its power-on value, whatever an interrupted switch-on or another firmware
  left). The hold-off, the restore, the boost and the switch's close and open are read back from the chips; the
  pulses go by their writes' status. Without the bus on, the PY32 takes the colours but the LEDs stay dark. The bus
  then stays on for the whole boot, on battery and with the screen dark too (its standby draw hasn't been measured),
  as with M5Stack's firmware; with no body answering, it goes off again.
- **When it fails:** if the bus can't be switched on, the LEDs stay dark and the firmware carries on without them
  (on USB the head still moves with the bus off; not checked on battery alone). If the body's power can't be
  confirmed (the AXP2101 unreadable in three reads, or the bus not confirmed off or the protection not confirmed on
  after about a second of retries), the servos are told to let go and nothing else drives the body until the next
  boot (the LEDs stay as they were); the firmware goes on starting the screen and voice. In SAFE mode the servos are
  told to let go, the bus is switched off (the boost only once the switch reads open), and the protection goes back
  on if it was left off.
- **Dark when it should be:** with the LEDs powered, they go dark at idle's settle even when torque was already
  off, and stay dark through a boot on a low battery or before the first battery reading.
- **Idle:** Off to conserve battery (saves ~80 mA).
- **Listening:** Glowing soft cyan/blue pulsing.
- **Thinking:** Gentle purple/magenta shimmering glow.
- **Speaking:** Responsive turquoise glow modulated by voice amplitude.

### 4. Dual-Mode Input
- Touch-to-talk: hold the on-screen mic.
- Physical push-to-talk: press the lateral `PWR` button on the CoreS3.

### 5. Camera
The CoreS3's front camera, a GC0308 (0.3 MP), takes photos for Muse (`CONFIG_MUSE_STACKCHAN_CAMERA`, on in
`devices/sdkconfig.muse-m5stack-stackchan`). Muse sees two commands:
- **`camera.capture`** takes a photo and returns it as a base64 JPEG in the reply (`payload.data_base64`, with
  `width`, `height`, `quality` and `bytes`), as the other camera boards do. 640x480, the sensor's full frame, by
  default, and the command's description tells Muse to leave the size out unless the user asks for a smaller photo;
  `"resolution": "320x240"` gives the frame halved each way (each pixel the mean of four), the size M5Stack's own
  StackChan firmware uses. The JPEG has the highest quality, in steps of 5, that keeps it within 150 KB: the encoder
  starts at 100 and steps down by 5 (95, 90 ... 20) until it fits; a photo that doesn't fit even at
  20 is an error. The command's 30 s cover the capture (the sensor streams 1.5 s for auto exposure and white
  balance to settle; the frame kept is the first in a buffer queued after that, and after the head has stopped),
  the upload and the reply.
- **`camera.last_photo`** returns the photo the robot kept, the same way, with `age_s` (seconds since it was
  taken; `null` when the clock wasn't set and the robot has restarted since). It takes no photo.

Where each photo goes:
- **Muse's files:** `camera/photo.jpg` in the gadget's folder (`workspace/gadgets/devices/<gadget>/`, the folder
  WebAssembly apps keep their state in), replaced each time, so Muse's other clients see it too. It goes over the
  session the command came on, or not at all. The reply's `file` names it. An upload that fails or runs out of
  time (it has until 22 s after the request) leaves the photo in the reply with `file` null and `upload_error`
  saying why; the capture still succeeds. A command that fails replies with an error, a sentence saying why (the
  camera busy, no token proof, the robot changing hands, what stopped the capture, and that the camera is off
  until a restart when a failure left it so, as a first start of the camera that fails does).
- **The robot:** one photo, in the `photo` partition of `partitions_muse_stackchan.csv` (152 KB at the end of the
  16 MB, taken from `mg_queue`, which the Wi-Fi Stack-Chan doesn't use; nothing else moves). A new photo
  replaces the last; a save cut short leaves none, never part of one. What a larger last photo left past the new
  one (or past a save that failed) is erased just after the reply (a camera command meanwhile runs right after it).
  A flash error during that erase leaves those old bytes until the next camera command's erase; a power cut, until
  the next photo or an owner change (what's still to erase is kept in RAM). The reply's `stored` says whether it was
  kept. The partition is wiped with the owner's other data when the robot changes hands. An owner change also stops
  a photo under way at its next step (before the sensor powers up or leaves reset, while it streams, before the photo
  is kept, before its upload opens, before and while it shows, before its reply is handed to the Muse connection);
  an upload already opened goes on to the session it was bound to, and a reply already handed to the connection
  follows the link's result rules (on Wi-Fi, that session; on a BLE device session, one reopened under the same
  pairing within 10 s can carry it). Either may still reach the Muse that asked for it before the connection
  closes, never another owner's. OTA keeps a board's
  table, so a robot updated over the air from the shared table keeps no photo (`store_error`, and
  `camera.last_photo`'s error, say its partition table has no photo partition) until it's flashed in full.

On the robot:
- **The privacy notice:** before the sensor leaves reset, the screen lights (a dark one too) and a red TAKING A
  PHOTO shows at its top, over whatever is there (a reply, the menu, a call), until the sensor is back in reset. It
  changes nothing under it, so a turn goes on. No photo is taken without it: a screen that doesn't light within
  1.5 s (the notice counts only once it's on a lit screen), or goes dark while the sensor wakes, runs or goes back
  into reset (Sleep now, or the robot powering off), ends the capture with an error. If the sensor can't be put
  back into reset, the notice stays, the reply says so (a photo's `camera_warning`, a failure's error message), and
  the camera stays off until a restart.
- **The head stays still:** from the notice until the frame is kept (or the capture fails), the motion task changes
  nothing: no new posture, whatever Muse's turn is doing (listening, thinking, speaking), no torque switched on or off
  and the LEDs as they are, so the photo isn't blurred. A mode change (idle's settle and glance with it) or a wake
  waits for the frame. A stall on the last move is still stopped, sleep and power-off still let go of the servos,
  and so does a low battery. No frame counts until the motion task has taken the hold and 1.5 s more have passed
  for the move under way to end (with the sensor's own 1.5 s, which run alongside). If whole frames came but the
  head's wait kept them all out by the capture's limit, that's no photo ("the head didn't stop"); no whole frame,
  or a stream that fails, is "camera sent no frame".
- **The photo:** then the photo itself, the 640x480 frame halved to fill the 320x240 screen, for 10 s or until a
  tap (or a talk press), then back to what was under it. The screen then times out as usual. In a voice call the
  call keeps its screens, and so do an app and a video's view: the photo isn't shown (and doesn't surface after).
  Neither is it while a picture of Muse's is still downloading (`display.draw_file`, `display.draw_url`, an image
  from a session), whose rows so far it would wipe: the reply's `shown` is false. If Muse draws on the screen while
  the photo shows (any `display.*` picture, an image from a session, an app or a video opening), the photo is wiped
  completely first, its 10 s with it: nothing drawn shows over part of it (a frame the screen is drawing at that
  instant can mix for that one frame; the next redraws all of it), and the new picture follows its own rules.
- **Power:** the sensor is held in reset between captures (its line on the AW9523, as at boot) and esp_video's
  frame buffers and the DVP controller exist only while a capture runs. esp_video itself starts at the first capture
  and stays started until a restart: its sensor object, SCCB device, DVP port and video device (small records, not
  measured) and the LCD_CAM clock. It isn't torn down after each photo because esp_video 2.0.1's teardown ignores
  an SCCB removal the bus refuses (the device stays, its handle lost) and ESP-IDF 6.0.3's DVP deinit takes the
  LCD_CAM clock's reference instead of releasing it; esp_video 2.0.1 also can't undo a start that fails part-way, so
  a first start that fails keeps the camera off until a restart, and a sensor it didn't find stays not found until
  then (each capture still shows the notice and says so; it isn't looked for again). The first capture turns the camera's LDOs on (as the BSP's
  `bsp_camera_start()` does, with its errors returned rather than aborting) and they stay on: the BSP's own camera
  "off" only lowers ALDO3 to 0.5 V, under a sensor whose SCCB pins share the bus with the touch panel, the AXP2101
  and both expanders.

Limits:
- **Command list:** link.register, the list of commands the gadget registers with Muse, must fit 8,192 bytes, or
  the gadget can't register with Muse. With the size test's longest legal names and network fields
  (`tests/test_link_device_description.py`), the stock Stack-Chan with the camera (and `sound.play`, on by default)
  registers 4,566 bytes. With WebAssembly apps as well it's 8,376 (measured with the same strings; the test keeps
  only builds that fit), over, while `sound.play` is on: such a build needs
  `CONFIG_MUSE_SOUND_PLAY=n` (8,139 bytes then). Another option that brings commands on top of the camera and apps
  goes over even then (the wake word makes it 8,416 bytes, the avatar face 8,867). Some combinations go over without
  the camera too (apps, the avatar face and the wake word: 8,416 bytes). More commands later may need that limit
  raised.
- One camera command at a time: another while one runs gets an error saying the camera is busy. The upload takes its turn with a WebAssembly
  app's whole-file write (`app.put`): one that finds the other under way reports it busy.
- A capture takes up to about 2.5 MB of PSRAM while the sensor streams: esp_video's two frame buffers, the DVP
  driver's own full-frame spare and the kept frame's copy, 614,400 bytes each. The DVP driver is ESP-IDF's
  (`CONFIG_CAM_CTRL_DVP_ENABLE` off in the overlay), which DMAs each frame straight into a PSRAM buffer, so its
  internal RAM is small: about 2 KB of DMA descriptors (151 of 12 bytes) and its controller. esp_cam_sensor's own S3
  driver receives into a buffer of internal RAM and copies it out with a task; the default 32 KB isn't there in one
  piece on a running robot, and at a size that fits the copy fell behind and tore the photo. Encoding the JPEG takes
  about 10 KB of internal RAM after that (Espressif's figure). Short of memory, the capture fails with a memory error,
  and the log line, written where it failed, gives the internal DMA heap's free bytes and largest block and PSRAM's
  largest block. The camera commands' 8 KB task (its stack in PSRAM) is made at the first and kept.
- The sensor runs at half its pixel clock, about 7.8 fps (its table's 16 fps halved; about 10 frames in the 1.5 s
  settle): at the full 20 MHz each line came in at 20 MB/s, and the DMA into PSRAM, which the code (run from PSRAM)
  and Wi-Fi share, lost bytes from most frames while the robot was busy, so most photos had a damaged band;
  Espressif's esp32-camera notes that YUV or RGB into PSRAM may miss data with Wi-Fi on. The divider (page 0, 0x28 =
  0x11) and the exposure steps, which count rows and so are halved to keep full speed's exposure times (anti-flicker
  63 rows for 50 Hz, levels 315; the table's minimum, 4 rows, stays, so the shortest exposure, in very bright light,
  is twice as long), are set after each open, as the sensor's init table resets them, and read back (the AEC switch by
  its enable bit): a sensor that doesn't take them fails the capture rather than stream at the full rate. The
  anti-flicker step stays the table's 50 Hz one.
- ESP-IDF's DVP driver reports a whole frame for YUYV whatever reached the buffer, so each buffer's last byte is
  marked before it's queued (0x00 and 0xFF in turn, written through the cache): a frame that still ends on its mark
  lost bytes (the DMA stops at the frame's end, VSYNC) and is dropped and taken again, and the log says how many were.
  A frame that lost none but gained bytes, or two merged across a missed VSYNC, still isn't detected; nor is one
  damaged in place without losing bytes.
- The JPEG is encoded in software: the ESP32-S3 has no JPEG encoder, and the GC0308 has no JPEG output (its driver's
  mode here sends YUYV). The encoder is Espressif's `esp_new_jpeg` from the ESP Component Registry, pinned to 1.0.2, a prebuilt
  library (no source) that takes the sensor's YUYV directly, optimized for the S3 (Espressif quotes about 13 fps
  for 640x480 at quality 60). It's what Espressif ships for this, the repository already pins
  prebuilt Espressif components (`esp-sr`, `bmi270_sensor`), and its license allows use on Espressif chips only,
  which is all this firmware runs on. A source encoder would have to be fetched and checked like libopus, and
  the small ones take RGB only, so a colour conversion first, without the S3 optimizations.
- There's no flash LED.

---

## Building from Source

With ESP-IDF v6.0.3 active:

```bash
cd esp32
./tools/muse/board.sh build stackchan
```

Then flash that build:
```bash
./tools/muse/board.sh flash stackchan /dev/cu.usbmodem2101
```

### Entering Download Mode (If Needed)
If the board does not restart into the bootloader automatically:
1. Connect via USB-C (the base USB-C port is recommended so cable tension does not interfere with motor movement).
2. Press and hold the **RST** button (next to the microSD card slot) for **3 seconds**.
3. Release when the green indicator LED lights up. The device is now in ROM Download Mode.

---

## Provisioning Your SDK Token (Zero-Recompile)

You do **not** need to recompile the firmware to add your private SDK token. The token is stored in NVS over serial:

### Step 1: Obtain Token
Generate your token from [gadgets.muse.ai/settings/sdk-tokens](https://gadgets.muse.ai/settings/sdk-tokens) (begins with `mgst_`).

### Step 2: Send Token Over Serial
Using a serial terminal (115200 baud) or Python:

```python
import serial, time

s = serial.Serial("/dev/cu.usbmodem2101", 115200, timeout=1)
time.sleep(1)
s.write(b">sdk_token=mgst_YOUR_TOKEN_HERE\n")
time.sleep(1)
print(s.read_all().decode(errors="replace"))
s.close()
```

The device will respond with `@sdk_token ok` and restart to use the token; then pair it with Muse.

---

## Hardware Pinout Reference

| Function | Pin / Interface | Notes |
|---|---|---|
| **Servos TX** | `GPIO 6` | UART1 TX @ 1 Mbps |
| **Servos RX** | `GPIO 7` | UART1 RX @ 1 Mbps (Feetech SCS0009 bus) |
| **Base I2C SDA** | `GPIO 12` | CoreS3 internal I2C bus |
| **Base I2C SCL** | `GPIO 11` | CoreS3 internal I2C bus |
| **Base Expander** | I2C `0x6F` | PY32L020 coprocessor (Pin 0 `VM_EN` servo power, Pin 13 12x WS2812C) |
| **PMIC** | I2C `0x34` | AXP2101 Power Management |
| **IO Expander** | I2C `0x58` | AW9523B |
| **Display SPI** | `GPIO 35, 36, 37` | 320x240 ILI9342C |
| **Touch I2C** | `GPIO 12, 11` | FT6336U Capacitive Touch (`0x38`) |
| **Audio Codec** | `GPIO 12, 11, I2S` | ES7210 PDM ADC + AW88298 I2S DAC |

---

## Power & Battery Best Practices

1. **Physical Power Switch:** The Stack-Chan base includes a physical slide switch on the rear/bottom. Ensure it is switched to **ON** to enable battery power and charging.
2. **Connector Seating:** Firmly press the CoreS3 screen unit evenly down into the Stack-Chan base to ensure complete contact across the 30-pin M-Bus connector.
3. **Charging Port:** Connect a 5V/2A USB-C charger directly to the CoreS3 side port (or base port) to charge the 550 mAh battery. Battery percentage and charging indicator are accessible via **Settings → Battery**.
