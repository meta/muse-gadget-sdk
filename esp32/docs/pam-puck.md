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

Voice notes can record up to 30 seconds, including pre-roll. The avatar worker
yields without blocking microphone capture; its clips resume afterward.
The PCM buffer grows only with 512 KiB of PSRAM left free. Under memory
pressure a note may stop at 15 seconds, or fail with a memory message if no
larger buffer can be allocated. A buffered note is retained for retry when it
cannot be sent.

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
same confirmed slot, again without erasing NVS. A future fork-hosted OTA needs
its own authenticated distribution and compatibility/rollback design; this
profile provides no OTA hosting or update path.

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

The face canvas is a 384-by-384 square aligned to the bottom of the
466-by-466 display, leaving black space above it. Personal stills are
centre-cropped to cover the canvas without stretching; use `--cover` on
`avatar_clips.py convert` to centre-crop non-square clips instead of adding
black bars. The round display also crops the square's corners. On the main
screen, status, captions and replies use dark translucent overlays. The
separate latest-reply page keeps its original layout and background. Black or
transparent space already present in an asset remains.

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
