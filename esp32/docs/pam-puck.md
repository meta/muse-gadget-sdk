# Pam puck profile

This local profile targets the Waveshare ESP32-S3-Touch-AMOLED-1.75C.
It adds live calls and personal still/clip playback to the normal Wi-Fi
profile. On an awake screen, a short press of the top button starts or ends a
realtime call; holding it records a voice note. Voice-note replies are text
unless a separate speech provider is configured; this profile does not add one.
The chat reply parser handles text fields and transcript text blocks; a native
reply audio attachment payload and codec have not been verified. Outbound
voice notes request `output_modality: text` and use base64-encoded PCM WAV,
which does not establish a reply format. The Linux client separately documents
a voice-modality TTS stream requested as `audio/mpeg`; it is not evidence of
an audio attachment in a note reply.
It disables Home Link OTA so a stock update cannot replace the custom app.
It does not enable wake word or the optional pixel-pack renderer.

The personal source is the default only if there is no saved source. Until a
personal still or clip is ready, the character canvas is hidden rather than
showing the built-in character. A previously saved Built-in selection is
preserved and can still be changed in Settings. Pairing, Wi-Fi and other
settings remain in NVS.

Voice notes record up to a hard **30 seconds** (including pre-roll), while
keeping avatar animations enabled. With `CONFIG_MUSE_PAM_OFFLINE_NOTES` and
`CONFIG_MUSE_LONG_VOICE_NOTE` both enabled, capture encodes 12 kb/s Opus into
one 30-second (45 KB) PSRAM segment that is allocated before recording starts,
keeping at least 512 KiB of PSRAM reserved, so the caption's cap (`n/30s`) is
the real cap. If that segment cannot be allocated the press fails with
`NOT RECORDED - low memory` instead of streaming an unkept note.

One note is one send: nothing is uploaded while recording. After the release
the whole note goes to `/chat/stream` in a single request (`Sending voice
note`, then `Note sent, waiting for Muse` once Muse has it). If Muse is out of
reach, older notes are still queued, or the upload fails, the whole note is
saved to `mg_queue` flash and the caption says so: `NOT SENT - saved for
online` or `NOT SENT - saved, will retry`; it later shows `Saved note sent`.
Notes saved by earlier 3-minute firmware remain readable and are still sent
whole.

With `CONFIG_MUSE_PAM_OFFLINE_NOTES`, notes recorded offline or not acknowledged
are saved in the existing `mg_queue` partition as 12 kb/s Opus, then decoded
and sent oldest first when Muse is reachable. The message includes the recording
time in Asia/Bangkok, or says it is unknown if the clock was unset. A CRC checks
the audio and timestamp; an unreadable note blocks the queue rather than being
silently deleted. Acknowledged notes are marked delivered. An interrupted
acknowledgement can cause a duplicate.

This first version reuses the BLE queue's flash format without enabling BLE
audio: at most 64 notes, no space reuse until all notes have been sent, and a
partially written tail can prevent further recording until the queue is cleared.
It reserves room for a maximum-length note before recording and refuses when
that space is unavailable. It does not trim silence or show queue capacity.
An account change or pairing reset clears the notes.

## Build

Use ESP-IDF **v6.0.3**, and keep any SDK token in its private fragment, not
in the repository. From `esp32/`, in an activated ESP-IDF shell:

```sh
idf.py -B build-pam-puck -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=build-pam-puck/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-waveshare-s3-175c;devices/sdkconfig.pam-puck" \
  build
```

If a token fragment is required, append its absolute path to the semicolon
list. Restrict access to the build directory: an image built with a token
contains it. A token provisioned by the web flasher is stored in NVS and takes
precedence over the built-in token.

## Safe USB update and rollback

Back up the existing app to a private location first. Verify the running
boot slot and the board's existing partition table before writing: this
profile's `partitions_muse.csv` places `ota_0` at `0x20000`, but writing that
slot does not select it if the device currently boots `ota_1`. Do not change
the partition table or OTA metadata merely to force a boot. Do not erase flash
or NVS. Once the device is confirmed to boot `ota_0`, write only the app:

```sh
python -m esptool --chip esp32s3 -p PORT -b 460800 \
  --before default-reset --after hard-reset write-flash 0x20000 build-pam-puck/muse-gadget.bin
python tools/muse/monitor.py PORT 30
```

Confirm the boot log, audio and connection, then test tap-to-call, hold-to-note,
side chat, Wi-Fi and Settings. To roll back, write the backed-up app to the
same confirmed slot, again without erasing NVS.

## Fork-hosted OTA updates

The `pam-puck` profile keeps `CONFIG_HOMEHUB_OTA_ENABLED` disabled so Link
setup `ota_url`, Link BLE `device.ota`, and `app_start_remote_ota` stay
refused/skipped and a stock image cannot overwrite this build. Instead,
`CONFIG_MUSE_PAM_OTA=y` compiles the shared `main/ota.c` engine with a
separate pinned entry point (`ota_start_pinned`) that fetches firmware only
from the fork's GitHub Releases manifest:

- Manifest URL (hardcoded):
  `https://github.com/utsavdotpro/muse-gadget-sdk/releases/latest/download/pam-puck-manifest.json`
- Allowed binary URL prefix:
  `https://github.com/utsavdotpro/muse-gadget-sdk/releases/`
- HTTPS only, including redirects (max 5; any downgrade off HTTPS is refused).
- Manifest size capped at 4 KiB; strict schema v1 validation (`schema == 1`,
  `board == muse-gadget-waveshare-s3-175c`, valid 64-hex `sha256`, `size` within
  the 4 MiB OTA slot, `url` ends with `/<file>`).
- Streaming SHA-256 and exact byte size are verified **before**
  `esp_ota_set_boot_partition()` commits the update; existing `esp_ota_end()`
  and image header/model checks stay active.

### Bootstrap once over USB

A puck running an older build with OTA disabled cannot check for updates yet.
Flash the first `CONFIG_MUSE_PAM_OTA=y` build once over USB (app-only, into
the confirmed boot slot, without erasing NVS/files/`mg_queue`). Every release
after that can be installed in one click from the puck.

### Version scheme (semantic versions)

Releases are semantic versions, and `esp32/version.txt` is the single source
of truth. It holds `MAJOR.MINOR.PATCH`; `cmake/version.cmake` turns it into
the version string every image embeds in `esp_app_desc_t.version`, which the
puck's **Settings > About** FW row shows.

| Bump | When |
|---|---|
| **MAJOR** | breaking: pairing, NVS or OTA-incompatible changes |
| **MINOR** | new features (many shipped since the `1.0.0+g…` builds, so the first semantic release is **1.1.0**) |
| **PATCH** | fixes |

- **Bump `esp32/version.txt` in the release PR, before merge.** It is the
  version that PR ships; merging without bumping means publishing is refused
  (the tag already exists).
- A release build embeds the clean `X.Y.Z` (the publish script passes
  `-DPROJECT_VER=<version.txt>`, which `version.cmake` documents as winning).
- Dev and local builds keep showing `X.Y.Z+g<sha8>` (and `.dirty` with
  uncommitted changes). **They are not publishable**: the script requires the
  embedded version to be exactly `version.txt`.
- The puck judges updates by numeric `MAJOR.MINOR.PATCH` only
  (`pam_ota_version_is_newer`): build metadata (`+g…`) is ignored, and equal
  numbers are never "newer", so a clean release and its dev builds never
  offer each other as an update. A puck on `1.0.0+g5a6031f5` therefore
  updates to `1.1.0` once.

### Publish steps (Mac, no GitHub Actions)

1. Merge the PR that bumps `esp32/version.txt` to `main` on
   `utsavdotpro/muse-gadget-sdk`.
2. Activate ESP-IDF **v6.0.3** in a shell on the Mac.
3. Run a local dry-run first (builds without any SDK-token fragment, checks
   no token/Wi-Fi secrets are embedded, runs host tests, writes manifest and
   renamed binary locally, uploads nothing):

```sh
python3 esp32/tools/publish_pam_puck.py
```

4. When ready to publish for real:

```sh
python3 esp32/tools/publish_pam_puck.py --publish
```

The script reads the release number from `esp32/version.txt` (relative to the
script, never the cwd), refuses anything but `MAJOR.MINOR.PATCH` (and the old
`999.0.0` placeholder), and builds with `-DPROJECT_VER=<that number>`.
`--publish` refuses a dirty tree, refuses `HEAD != origin/main` (and refuses
`--allow-non-main`), refuses any non-empty `CONFIG_GADGET_SDK_TOKEN`,
`CONFIG_HOMEHUB_WIFI_SSID`, or `CONFIG_HOMEHUB_WIFI_PASSWORD`, refuses
`CONFIG_HOMEHUB_OTA_ENABLED=y`, and refuses to overwrite an existing tag or
release (publishing the same version twice is impossible: bump
`esp32/version.txt` instead). Non-`--skip-build` runs cleanly wipe the
dedicated `esp32/build-pam-puck-release` directory (guarded to stay inside
`esp32/` with a `build-pam-puck` prefix and reject symlinks) so CMake never
reuses a stale `PROJECT_VER`; the script then asserts the embedded binary
version is exactly `version.txt` — rejecting `+g…`, `.dirty` and any
mismatch — before writing any manifest or creating a release. The manifest's
`version` is that clean number, and `git_sha` is the full `HEAD` sha.

The release is tagged `pam-puck-vX.Y.Z` with the asset
`pam-puck-vX.Y.Z.bin` (e.g. `pam-puck-v1.1.0` /
`pam-puck-v1.1.0.bin`) plus `pam-puck-manifest.json`. Only the **latest**
firmware release is kept in GitHub Releases so storage does not fill up:
after the new release is created **and** both uploaded assets
(`pam-puck-vX.Y.Z.bin` with matching size and non-empty
`pam-puck-manifest.json`) are verified present, `--publish` deletes all older
`pam-puck-*` releases and their tags (`--cleanup-tag`). Older releases are
never deleted before the new upload is verified, and any cleanup failure is
reported loudly as an error. Dry-run prints which older `pam-puck-*` releases
would be deleted without deleting anything. The `pam-puck-` prefix also keeps
the fixed
`releases/latest/download/pam-puck-manifest.json` URL working unchanged.

Rolling back: because only the latest release is kept, publish a **higher
patch** version (bump `esp32/version.txt`, merge, publish), or flash the
older build over USB. No backend or Railway service is used; GitHub Releases
alone serves the manifest and firmware binary.

### One-click update on the puck

1. Open **Settings > About**. The **FW** row shows the running version
   (`X.Y.Z` on a release build, `X.Y.Z+g<sha8>` on a dev build; 5 taps on
   **FW** still enables developer mode).
2. Tap **Check for update** right below **FW** (no auto-check or auto-install).
3. States: `Checking...` -> `Up to date <version>` or
   `Update <version> - tap to install`.
4. Tap again to install (`Downloading... <pct>%` -> `Rebooting...`). On battery
   below 30% without USB power, the puck refuses to start the install with a
   plain message. Any error shows a plain reason with `tap to retry`.

### Interrupted updates, rollback, and preserved data

- OTA writes only the inactive app slot (`ota_0` or `ota_1` in
  `partitions_muse.csv`). `nvs`, `files`, and `mg_queue` are untouched, so
  Wi-Fi, token, settings, avatar pack, and offline voice-note queue persist.
- Power loss or network interruption during download leaves the boot partition
  unchanged, so the old firmware still boots.
- After a committed update, the new image boots `PENDING_VERIFY`.
  `ota_verify_task` in `main/app.c` waits up to 300 s for the control
  WebSocket (`noise_ctrl_is_connected()`): if healthy, it marks the image valid
  and cancels rollback; otherwise it calls
  `esp_ota_mark_app_invalid_rollback_and_reboot()` to revert automatically.

### Security warning and trust anchor

- **Public assets / no embedded tokens:** GitHub Releases on the public fork
  are world-readable. Never build a published release with a token fragment;
  `publish_pam_puck.py` refuses any build with a non-empty SDK token or Wi-Fi
  credentials. The device token lives in NVS and takes precedence.
- **Trust anchor:** TLS certificate verification (`esp_crt_bundle_attach`) +
  hardcoded repository URL + manifest SHA-256 pinning. Note that the
  repository's `dev_signing_key.pem` is **public** (`CONFIG_HOMEHUB_DEV_BUILD=y`),
  so the RSA app signature alone is **not** a trust anchor. Private-key
  signing is a future owner decision; no private key is generated or committed
  here.

## Pam work status

The fourth swipe page sits between Latest Reply and the face. It starts with
empty cells; no task feed exists in avatar sync. Chat's `agent.status` and
`task.status` events report run activity, not a ranked four-item work list.

The device advertises `pam.work_status` on its existing authenticated Link
command channel. Pam can invoke that command on this puck with one string
parameter, `items_json`, containing a complete ordered JSON array of zero to
four objects. Each object has a short `title` (at most 63 UTF-8 bytes) and a
`status`: `in_progress`, `waiting_for_utsav`, `done`, or `blocked`. An optional
`updated_at` is the item's non-negative integer Unix timestamp in seconds.
Without it, or while the device clock is unset or earlier than that timestamp,
no item age is shown. For example, `items_json` can be `[]` to clear the grid. A successful command
replaces the whole snapshot in RAM; it is cleared on account/server changes
and reboot. It does not update other gadgets.

Example command parameters (replace the illustrative title):

```json
{"items_json":"[{\"title\":\"<work item>\",\"status\":\"in_progress\",\"updated_at\":1798360000}]"}
```

Pam must send the snapshot on changes and repeat it every 5 minutes; there
is no automatic producer in this repository. The page marks the snapshot
stale after 12 minutes. That is receipt age, not proof that Pam's underlying
task data is current. Long titles scroll within their quadrants. The VM's ability to route
this new command and real puck behavior remain unverified.

[Status mock (example data only)](pam-work-status-mock.svg).

## Done-cards

`pam.done_card` (`CONFIG_MUSE_PAM_DONE_CARD`) takes typed `type`
(`money_out`, `money_in`, `message_sent`, `reminder_set`, `done`, `failed`),
`main` (1-24 printable ASCII chars) and optional `subline` (0-40 chars; a
middle dot shows as `|` and an em dash as `-`, any other non-ASCII is
refused). A refused payload changes nothing. Eyebrow, colours, icon and sound
come from `type`. The card shows for 4 s over Home, Latest Reply or Status, and
a tap dismisses it to the screen under it. During a call, recording, PIN lock,
sleep, Settings, pairing or the update confirm the latest card waits up to 60 s
(a newer one replaces it). It never writes a Latest Reply entry. Sound uses the
app-tone mechanism, enabled by a hidden symbol selected by done-cards; it
respects speaker mute and yields to voice activity.

Main text uses a subset Montserrat (2 bpp; space, `' + , - . : 0-9 A-Z a-z`)
at 56, 44 or 36 px, picked by the widest that fits one line. Text outside the
subset, or too wide for 36 px, falls back to the built-in 28/20/16/14 px.
The subline uses the built-in 28/20/16/14 px. Regenerate the subset fonts with
`tools/muse/gen_done_card_fonts.sh`.

## Personal animation

Follow [avatar-sources.md](avatar-sources.md#phone-animation-development-preview)
to export the paired avatar's available clips, convert them with ffmpeg, and
install the pack through USB. Keep personal clips and packs outside Git. The
phone identity may not supply all six clips; unavailable or stale clips fall
back to the synced personal still or idle. Clips are not regenerated
automatically when the avatar changes. They are prerecorded video, not the
phone's interactive 3D rig, and there are no personal talking, listening,
error or shutdown rigs. Call listening/speaking plays paced idle when a pack
is available; voice notes retain the personal frame.

For clips with a predominantly black border, the converter can bake an office
photo into the animation with `--cover --background PHOTO`. It verifies
the border on every output frame and removes black connected to the top-left
corner offline; this is not general video segmentation and can damage dark
details connected to that corner. Review every clip before installing. The
resulting H.264 is opaque: a still fallback, a missing pack, or an avatar
refresh does not acquire the office background. Settings and Latest Reply do
not use the animation pack.

The face canvas is a 416-by-416 square aligned to the bottom of the
466-by-466 display (`s_big_y = +25`, `x = 25..441`, `y = 50..466`), enlarging
the avatar by +8.3% over the previous 384-by-384 canvas while keeping `Ready`,
the upper-left speaker button, and both side clock/date stacks completely clear
(`0 px` overlap on the current avatar). Both personal stills and
animated/speaking clips share `muse_avatar_cover_fill_plan()` and
`muse_avatar_blit_alpha_cover_plan()`: non-square images are centre-cropped to
cover the canvas without stretching, and trailing near-black bottom rows are
filled automatically (shifting down when the top edge is black, or zooming up
to 4/3x when the top edge is non-black) so the subject reaches the round bottom
bezel with no black gutter. Use `--cover` on `avatar_clips.py convert` to
centre-crop non-square clips instead of adding black bars. On the main screen,
status, captions and replies use dark translucent overlays (or transparent
home clock/Ready overlays). The separate latest-reply page keeps its original
layout and background.

## Home clock and SNTP sync

With `CONFIG_MUSE_PAM_HOME_CLOCK=y`, the top 82 px black band above the 384 px
bottom-anchored avatar holds only compact connectivity/power status and
lavender `Ready` (`#A78BFA`) on transparent backgrounds with no patchy
rectangles. The synced date and 12-hour clock sit in two vertical side stacks
with a uniform 44 px row pitch and fixed 26 px tabular digit cells
(`lv_font_montserrat_40` numerals, `lv_font_montserrat_18` labels):
- Left stack (`x = 74`): weekday (`y = 242`, `#968FAF`), 2-digit day (`y = 286`, `#A78BFA`), month (`y = 330`, `#968FAF`).
- Right stack (`x = 392`): 2-digit 12-hour (`y = 190`, `#F5F4FA`), 2-digit minute (`y = 234`, `#A78BFA`), `AM`/`PM` (`y = 278`, `#968FAF`).

Side microphone and power hint icons are hidden while physical button controls
and the original upper-left quick-mute speaker button stay untouched in their
firmware position and size. When the clock is unset, unpaired, or showing the
read-reply page, both side stacks are hidden cleanly.

With `CONFIG_MUSE_PAM_SNTP_SYNC=y`, the device starts ESP-NETIF SNTP when Wi-Fi
connects using `pool.ntp.org` with `time.google.com` fallback
(`CONFIG_LWIP_SNTP_MAX_SERVERS=2`), resyncs hourly
(`CONFIG_LWIP_SNTP_UPDATE_DELAY=3600000`) and on Wi-Fi reconnect
(`esp_sntp_restart()`), and applies synced UTC time through `muse_clock`.
No extra API key or task is needed. If an offset has already been saved in NVS
or supplied by the phone/console (for example via
`clock=UNIX_SECONDS[,OFFSET_MINUTES]`), that offset is preserved; otherwise
`CONFIG_MUSE_PAM_CLOCK_UTC_OFFSET_MIN` is used as a non-persisted default
(`420` minutes = Asia/Bangkok, UTC+7, no DST).

## Upstream sync

Keep the profile in `devices/sdkconfig.pam-puck` and this document separate
from the upstream board overlay. Review the small avatar selection and
personal-first changes when rebasing onto upstream, then build and test in a
fresh build directory. Never push to upstream.
