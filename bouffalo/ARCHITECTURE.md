# Source architecture

The default application is a core Muse endpoint. Media features are selected
at build time and isolated through port/muse_media.h. Disabling media removes
its sources, initialization, capability declarations and command dispatch.

```text
main.c                       Board startup, identity and Wi-Fi events
port/                        Muse protocol and Bouffalo platform adapters
components/muse/             Optional media business logic
components/muse/boards/      BL618DGDK and BL616CL AVE V10 hardware backends
drivers/audio/player/       Project-owned SDK-derived player
drivers/display/            DSI and EK79007 drivers
assets/fonts/                Compressed font data, decoder and provenance
configs/                     Optional profile definitions
cmake/                       Optional build fragments (Home Link)
tools/                       Dependency, build, serial and computer TTS tools
tools/tests/                 Reusable native/Python regression tests
```

## Core

muse_ble.c handles advertising, GATT, committed ATT long writes, fragment
assembly and the provisioning message entry. link_pairing.c,
pairing_transcript.c and pairing_signer_policy.c implement pairing and its
confirmation/authentication policy. muse_pairing_button.c owns the physical
BOOT confirmation input. The device stops advertising after setup and
resumes after credential removal.

muse_cloud.c owns HTTP registration, persistent credentials, refresh/revocation
and reconnect scheduling; it verifies Wi-Fi credentials by rejoining before
saving them. It checks the allowed server hosts, prefers the VM selected by
the phone when available, and commits a new setup only after registration.
A failed attempt restores the saved network. muse_noise.cpp integrates the shared Noise
core, registration, business heartbeat and command/result transport. Incoming
reassembly and outgoing frames use separate PSRAM buffers.
The control stream consumes one bounded JSON record at a time.
muse_control.c validates control events; muse_commands.c declares device.health.
muse_json.c rejects malformed/trailing input and provides bounded JSON printing.

muse_connection.hpp provides the shared socket/TLS/WebSocket transport.
muse_http.cpp provides shared HTTPS JSON/download operations. muse_platform.c
supplies time and randomness; MbedtlsCryptoBackend.cpp adapts cryptography to the
official core. Certificate and hostname validation require a synchronized clock.
The project TLS configuration selects muse_tls_memory.c on BL616CL to keep
large TLS allocations in PSRAM. The SDK allocator and hardware DMA policy
remain responsible for other platform resources.

## Home Link (optional)

muse_home_link.c owns the tunnel netif, NAPT, keepalive and stream 2 state on
the Noise session task; muse_tunnel_wire.c validates incoming packet batches.
muse_discovery.c runs the upstream net_discovery.c (adapted at build time by
cmake/home_link.cmake through muse_discovery_adapter.h) on a worker and posts
its result asynchronously. See HOME_LINK.md.

## Media

muse_media.c owns feature hooks, routing and configuration. Capability schemas
live in muse_media_commands.c. muse_audio.c manages recording/playback workers;
muse_input.c and muse_input_gate.h implement push-to-talk on an optional
dedicated GPIO and block it during pairing. muse_chat.cpp uploads voice and
associates replies with the active request. Cancellation invalidates the capture
before the audio worker can publish its PCM snapshot. muse_display.c renders text/images and computes UTF-8 reply pages.
muse_voice_wav.c reads a virtual 16 kHz WAV from the owned 8 kHz PCM snapshot
in bounded chunks. muse_resample.c provides streaming 8-to-24 kHz playback
interpolation when requested by the selected board.
muse_tts.c requests the owner-configured HTTPS service, downloads and prefetches
audio from the same origin, then switches reply pages when playback starts.

muse_board.h is the hardware interface. board_bl618dgdk.c and its GPIO backend
own codec/I2S/PA/display operations. drivers/audio/player/ replaces the SDK's
player source while retaining its codec API and attribution. Board-specific
register access does not belong in protocol or cloud code.
boards/board_bl616cl_ave_v10/ owns ES8388, ST7796 DBI and serialized access to
the shared SW1/DC pin. The build selects one media backend; core builds exclude
both. Framebuffer dimensions and codec metadata come from the selected board.

Slow operations run in workers with owned parameters, request IDs and session
generations. Queue acceptance and completed results have distinct meanings.
Stale session results are discarded. Display scenes prevent an old reply or
prefetch from overwriting a later prompt, recording or explicit display command.

## Data paths

```text
Muse App -> Muse cloud -> TLS/WebSocket/Noise -> command router
  -> core handler or optional media worker -> link.result -> App

Dedicated switch -> recording -> Muse voice upload -> associated text reply
  -> display paging -> optional computer TTS -> prefetch -> speaker
  -> page update at playback boundaries
```

Computer neural TTS is optional. It does not run on the MCU and is not an
implementation of Muse's cloud stream_tts interface. Video, wake words, AEC
and ESP32 OTA are not advertised by this port.

Private configuration, recordings, model weights and logs belong in ignored
local/ and docs/ directories. Build outputs belong in ignored build directories.
