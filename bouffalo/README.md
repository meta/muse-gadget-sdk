# Muse gadget port for Bouffalo BL616CL and BL618DG

The Bouffalo platform port for BL616CL and BL618DG builds with the Bouffalo SDK.
The default core supports Muse BLE community pairing, Wi-Fi provisioning, authenticated
cloud registration, Noise sessions, reconnection and the device.health and device.guide commands.
Optional profiles add display, audio, push-to-talk voice and computer-hosted TTS
on BL618DGDK and BL616CL AVE V10 through separate board backends.
It registers as a Muse gadget following [the device protocol](../protocols/DEVICE.md):
`device_family` "gadget", a per-board `model_id` (`bouffalo-<board>`), the
board name as `metadata.model_name`.
This third-party port does not imply official Muse certification.

## Hardware

| Board | SDK board | Reference | Product page |
| --- | --- | --- | --- |
| BL618DG-DK (tested with dual antennas) | `bl618dgdk` | [Bouffalo SDK BSP](https://github.com/bouffalolab/bouffalo_sdk/tree/c789267800a3bf9dd4a5d1514791a9a9562c002b/bsp/board/bl618dgdk) | [Taobao](https://item.taobao.com/item.htm?id=1076673923661&skuId=6294607966423) |
| BL616CL AVE V10 | `bl616cl_ave_v10` | [Bouffalo SDK board guide and schematic](https://github.com/bouffalolab/bouffalo_sdk/blob/c789267800a3bf9dd4a5d1514791a9a9562c002b/bsp/board/bl616cl_ave_v10/README.md) | [Taobao](https://item.taobao.com/item.htm?id=1097723035963&skuId=6321693970881) |

For the tested BL618DG-DK dual-antenna setup, connect the Wi-Fi antenna to J8
and the BLE antenna to J10. BOOT is
the active-high GPIO33 confirmation input; release it after a pairing prompt,
then press it to confirm. BL616CL AVE V10 uses the SDK `bl616cl_ave_v10`
board and the combo RF path. Its SW1 (BOOT) confirmation input is active-high
GPIO36; SW2 is reset. The generic `bl616cldk` profile leaves confirmation
disabled until its board wiring is verified.
Provide stable power and a USB UART connection. The board network must reach
Muse HTTPS/WSS endpoints and a usable time source for certificate validation.
Media-specific wiring is documented in [MEDIA.md](MEDIA.md).

## Dependencies and configuration

See [DEPENDENCIES.md](DEPENDENCIES.md) for the SDK baseline and
[SDK_REPRODUCTION.md](SDK_REPRODUCTION.md) for independent SDK acquisition.
Run the commands below from `bouffalo/`. The build uses Noise core and, for
media builds, minimp3 from this Muse SDK checkout. Set `BL_SDK_BASE` to
the public Bouffalo SDK checkout at the revision pinned in
[SDK_CORE_BASELINE.json](SDK_CORE_BASELINE.json).

```sh
cp private_config.example.h private_config.h
```

Edit private_config.h locally to set the SDK token. Leave Wi-Fi credentials
empty for App provisioning. The file is ignored. DNS override and TTS URL are
optional configuration fields; there are no bundled personal network settings.

## Build the core

```sh
make CHIP=bl618dg BOARD=bl618dgdk CPU_ID=ap CPU_MODEL=b0 \
  BUILD_DIR=build_core COEX_DUAL_ANT_VALIDATION=ON \
  BL_SDK_BASE=/path/to/bouffalo_sdk \
  CROSS_COMPILE=/path/to/riscv64-zephyr-elf-
python3 tools/validate_core_build.py --build-dir build_core
```

For BL616CL, use the board's default memory layout and the combo RF path:

```sh
make CHIP=bl616cl BOARD=bl616cl_ave_v10 \
  DEFCONFIG=configs/bl616cl-ave-core.defconfig BUILD_DIR=build_bl616cl_core \
  COEX_DUAL_ANT_VALIDATION=OFF \
  BL_SDK_BASE=/path/to/bouffalo_sdk \
  CROSS_COMPILE=/path/to/riscv64-zephyr-elf-
python3 tools/validate_core_build.py --build-dir build_bl616cl_core --chip bl616cl
```

See [BL616CL.md](BL616CL.md) for target scope, board setup and usage.

Use a separate build directory for each profile and RF mode. The dual-antenna profile selects the SDK board topology and enables its required board approval.
The application slot is 2 MiB. The artifact checker verifies the actual compiled
sources, shared Muse source paths, RF agreement, image size and exclusion
of media implementations and development commands from the core.

## Flash and connect

Identify the intended USB UART before flashing, especially with multiple boards.
Close competing serial readers and use the generated partition/image config:

```sh
python3 tools/flash_core.py --sdk-root /path/to/bouffalo_sdk \
  --build-dir build_core --chip bl618dg --port /dev/ttyACM0 --log local/flash.log
python3 tools/core_serial.py --help
```

The flash helper checks core dependencies and artifacts before invoking the
SDK loader with verification and reset. It does not mass erase the device.
In Muse App, discover MuseGadget followed by its MAC-derived suffix, confirm
with BOOT, select the Wi-Fi network and submit its credentials. Once registered,
invoke device.health to read the chip, uptime, heap and Wi-Fi state, or
device.guide for the usage guide of the selected build.

Persistent credentials support automatic reconnect. A paired device stops
advertising over BLE and rejects new pairing requests. To pair it again,
disconnect it in Muse App while it is online and wait for the board to clear
the pairing and advertise again. If the board is offline, use `muse_unpair`
on its UART and wait for `MUSE CREDENTIALS_CLEARED`. For devices previously paired
with experimental firmware under a different identity, disconnect the old entry
in the App and pair the community gadget. The community firmware uses the
`gadget-` node ID prefix and its own credential storage key. muse_status reports local
state. muse_pair_button reports the confirmation input. muse_unpair clears
the saved Muse pairing and Wi-Fi credentials locally.

## Optional features and maintenance

- [MEDIA.md](MEDIA.md): hardware, profiles, media commands and voice reply paging.
- [HOME_LINK.md](HOME_LINK.md): LAN access tunnel and device.discover.
- [ARCHITECTURE.md](ARCHITECTURE.md): source structure and ownership.
- [tools/TTS_SERVICE.md](tools/TTS_SERVICE.md): optional computer TTS setup.
- [SDK_REPRODUCTION.md](SDK_REPRODUCTION.md): acquire the pinned SDK revision.

```sh
BL_SDK_BASE=/path/to/bouffalo_sdk \
  python3 -m unittest discover -s tools/tests -v
```

Host tests cover protocol, crypto, input, rendering and TTS behavior. A passing
host suite does not replace device/App verification. Optional slow relay checks
are enabled with MUSE_TTS_SLOW_TEST=1. Keep generated reports and logs in local/.
See LICENSE and per-directory provenance/license files for source attribution.
