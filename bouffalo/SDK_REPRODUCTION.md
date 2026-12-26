# Reproduce the Bouffalo SDK build

Run these commands from `bouffalo/` in a Muse SDK checkout. Start with a
fresh destination alongside the Muse repository. The pinned public SDK
includes all required components in a single Git tree. No submodule setup
or local SDK changes are required.

```sh
set -e
export BL_SDK_BASE="$(cd ../.. && pwd)/bouffalo_sdk_public"
url=$(python3 -c 'import json; print(json.load(open("SDK_CORE_BASELINE.json"))["url"])')
revision=$(python3 -c 'import json; print(json.load(open("SDK_CORE_BASELINE.json"))["revision"])')
mkdir "$BL_SDK_BASE"
git -C "$BL_SDK_BASE" init
git -C "$BL_SDK_BASE" remote add origin "$url"
git -C "$BL_SDK_BASE" fetch --depth=1 origin "$revision"
git -C "$BL_SDK_BASE" checkout --detach FETCH_HEAD
python3 tools/check_core_dependencies.py --sdk-root "$BL_SDK_BASE"
```

To reuse an existing checkout, set `BL_SDK_BASE` to its root and run the
checker before building. Resolve any mismatch first. Preserve local changes
and use separate build directories when switching SDK versions.

Install the [build dependencies](DEPENDENCIES.md) and set `CROSS_COMPILE`
to the full toolchain prefix. The parent Muse SDK supplies the locked Noise
sources. An empty local configuration is sufficient for a build check.

```sh
export CROSS_COMPILE=/path/to/riscv64-zephyr-elf-
test -f private_config.h || cp private_config.example.h private_config.h
make CHIP=bl618dg BOARD=bl618dgdk CPU_ID=ap CPU_MODEL=b0 \
  BUILD_DIR=build_repro COEX_DUAL_ANT_VALIDATION=ON
python3 tools/validate_core_build.py --build-dir build_repro
python3 -m unittest discover -s tools/tests -v
```

See [README.md](README.md) for the BL616CL build and hardware setup.
Configure the SDK token locally before App onboarding. Image hashes include
build metadata. Validate each build before flashing.
See [MEDIA.md](MEDIA.md) for the optional profiles and decoder requirements.
