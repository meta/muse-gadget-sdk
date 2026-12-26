`link_pairing_v5.json` is unmodified public synthetic test data from
meta/muse-gadget-sdk at
`463bd2a05380fea4211b0099ad0f70933c108b20`,
`esp32/tests/vectors/link_pairing_v5.json` (Apache-2.0).

No device/account credentials are included. Never provision these example keys.
Host tests execute this port's C transcript builder and compare exact bytes and
SHA256 to upstream community/fleet vectors. They do not establish that the
complete BLE ECDH/HKDF/GCM handshake passes on hardware.

`test_pairing_crypto.py` also compiles the actual `port/link_pairing.c` with the
SDK's portable mbedTLS: compares P-256/HKDF directional keys and session IDs,
decrypts upstream AES-GCM client_finished, rejects replay/tamper/expired state,
and enforces arming/generation checks for physical confirmation. Only time,
RTOS and blinding RNG are faked. The fleet vector exercises shared key material,
not manufacturer attestation or eFuse. Injecting public vector state does not
replace a real BLE hello/fragmentation/long-write hardware test.
