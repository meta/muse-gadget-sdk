# Dependencies

## Firmware

Build from a Muse SDK checkout containing both `bouffalo/` and `esp32/`.
The core uses `esp32/components/noise_core`, the pairing sources and
`noise_upgrade.h` in `esp32/main`, and the server host policy in
`esp32/components/muse`. Home Link also builds `esp32/main/net_discovery.c`.
The build checks verify the shared source paths in `compile_commands.json`.

[SDK_CORE_BASELINE.json](SDK_CORE_BASELINE.json) pins the public
[Bouffalo SDK](https://github.com/bouffalolab/bouffalo_sdk) for both boards.
The pinned tree includes the wireless libraries, board support and build tools.
Follow [SDK_REPRODUCTION.md](SDK_REPRODUCTION.md) for checkout instructions.

Use the GNU `riscv64-zephyr-elf` toolchain from
[Zephyr SDK 1.0.0-rc1](https://github.com/zephyrproject-rtos/sdk-ng/releases/tag/v1.0.0-rc1)
(GCC 14.3.0). Select the archive for your host and set `CROSS_COMPILE` to
the full prefix ending in `bin/riscv64-zephyr-elf-`. This port uses the
compiler only. The firmware builds with the Bouffalo SDK.
Build tools include Make, CMake, Python 3.9+ and the Python packages
required by the SDK Kconfig and packaging utilities.

```sh
python3 tools/check_core_dependencies.py --sdk-root /path/to/bouffalo_sdk
```

The checker compares the checkout's HEAD with the pinned commit and reports
staged and unstaged changes to tracked files. Use a fresh checkout to exclude
untracked files.

## Optional media

The media builds compile `esp32/components/minimp3` from the same checkout.
Media requires the SDK multimedia codec APIs and the project-owned audio player
and display drivers. The font sources have attribution files under assets/fonts/.

The default core has no decoder, sample audio, display or computer dependency.

## Host tools

Core artifact helpers use Python's standard library and the toolchain.
Host protocol tests also need a native C compiler, portable mbedTLS and cJSON
from the SDK. Paging/encoding tests require a native C++ compiler.
Serial tools need pyserial. Font generation requires Pillow and the original
font matching assets/fonts/font_provenance.json. Install general host packages
with tools/requirements.txt. Neural TTS dependencies are separately pinned in
tools/requirements-tts-neural.txt; model weights are acquired separately under
their own licenses and are never bundled in this repository.

## Updating dependencies

Review changes against a clean public SDK checkout before changing the pinned
commit in SDK_CORE_BASELINE.json. Keep shared SDK fixes upstream. The port
requires no SDK patches or private component checkouts.
Run the Bouffalo host tests after changes to the shared Muse sources.

This baseline uses SDK SYSINIT for board, storage, RF, TCP/IP and Wi-Fi startup
before main(). The application starts its own services without repeating those
initializers or starting the scheduler. BL618DG RF topology is selected through
SDK Kconfig. The corresponding wireless components include all supported
RF topologies and use the selected board topology at runtime. The local
audio player uses the SDK channel controls with board-specific microphone masks
and native microphone gain in dB. Preserve these contracts when updating.

Run the dependency checker, host tests and core/media builds for both targets.
Verify startup, saved-network recovery, App interaction and optional voice/TTS on
the intended hardware before replacing a working installation. Keep run logs and
machine configuration outside version control.
