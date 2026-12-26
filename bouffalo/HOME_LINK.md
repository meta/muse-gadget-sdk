# Home Link

Home Link lets the Muse agent reach devices on the board's LAN. It follows the
official ESP32 client in [esp32/main](../esp32/main). It is off by default; enable it with `CONFIG_MUSE_HOME_LINK` (requires PSRAM), for
example by selecting a Home Link profile in the [media build commands](MEDIA.md).

| Board | Defconfig |
| --- | --- |
| BL618DGDK | `configs/home-link-media-tts.defconfig` |
| BL616CL AVE V10 | `configs/bl616cl-ave-home-link-media-tts.defconfig` |

The feature flag enables the tunnel and discovery. Community firmware offers a
`gadget-` node ID. With a Muse-issued Home Link device token, define
`MUSE_HOME_LINK_PRODUCT` in the ignored `private_config.h` to offer a
`homelink-` node ID and use the existing Home Link credential key. Pair each
identity separately. See the [Muse product integration guide](../esp32/docs/product-integration.md#node-id-prefix).

## Behavior

- After `link.register` is acknowledged, the session opens stream 2 with
  `POST /api/gadget/tunnel` on the VM's Gadget API, the same Noise session
  and service as link control (`POST /api/gadget/control`).
- Body chunks carry batches of IPv4 packets, each prefixed by a 16-bit
  little-endian length; MTU is 1280. A single zero byte is a keepalive.
- An lwIP interface 10.42.0.1/24 forwards tunnel traffic to the Wi-Fi LAN
  through NAPT (32 entries). Only unfragmented IPv4 TCP, UDP and ICMP are
  accepted; a malformed batch is dropped as a whole.
- The device sends a keepalive after 20 s without traffic.
- A refused, reset or ended stream, an open that gets no answer within 30 s,
  or 65 s without inbound data takes down only the tunnel. The link-control
  session and its commands, such as `device.health`, stay available. The
  stream is reopened 5 s after the previous attempt; when the device gave up
  on its own or a refusal left the stream open, it first resets stream 2 so
  the server releases the id.
- Voice requests use stream IDs from 3 upward.
- `device.discover` runs the upstream `net_discovery.c` (ARP, mDNS, SSDP,
  WS-Discovery, SNMP, NetBIOS, vendor probes) on a worker and returns its result
  asynchronously. The result budget is reduced from 256 KiB to 7000 bytes to
  fit the 8188-byte control message limit; truncation is reported in the result.

## Requirements

Builds use `esp32/main/net_discovery.c` from the parent Muse SDK checkout. It is listed in
MUSE_NOISE_CORE_LOCK.json and fetched by tools/fetch_muse_noise_core.py.
The CMake step generates an adapted copy in the build directory; the checkout
is not modified.

## UART commands

```text
muse_homelink   Show connection state and tunnel packet counters
```

## Limits

- IPv4 only; no IPv6, fragments or other IP protocols.
- The tunnel subnet 10.42.0.0/24 must not overlap the LAN.
- Reachability is not authorization: LAN devices still need their own
  credentials, and the agent decides what to send.
