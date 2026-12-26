# Development guidelines

This repository targets BL616CL and BL618DG using Bouffalo SDK and the pinned
Muse Noise core. Keep the default core independent of media and computer services.
Enable display, audio, voice and TTS only through the documented profiles.

Follow the official protocol sources recorded in MUSE_NOISE_CORE_LOCK.json.
Declare only implemented commands; do not identify this target as ESP32 or
advertise ESP32 OTA. Keep chip registers and GPIO wiring in board/driver code.
Use the documented board schematic and BSP before changing pin assignments.

Keep source, comments, documentation, filenames and commit messages in English.
Use Unicode escapes or numeric code points for internationalization fixtures.
Keep public license and source attribution notices with derived code.

Commit final implementation, reusable tests and operational documentation.
Keep development journals, test run results, raw logs, recordings, model weights,
firmware and machine configuration in ignored local/, docs/ or build directories.
Never commit passwords, SDK tokens, private keys or device/account credentials.
Do not push without an explicit user instruction.

Run relevant host tests and profile builds when changing shared code. Distinguish
build checks from actual device and App behavior. Never flash a device without
identifying the intended target. Implement shared SDK fixes in the corresponding SDK repositories and record
their committed revisions. Do not maintain application-owned SDK patch files
or rely on undocumented edits in an external workspace.
