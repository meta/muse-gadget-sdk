# Computer-hosted TTS

The optional media-tts firmware uses a reachable computer service for speech.
The core profile does not depend on this service. tts_service.py manages the
TTS server and an optional Windows-to-WSL relay, without installing a system
service or modifying firewall settings. Use a trusted local network; this
service does not implement authentication for public deployment.

## Engine and configuration

```sh
python3 -m venv local/tts-venv
local/tts-venv/bin/pip install -r tools/requirements-tts-neural.txt pyserial
cp tools/tts_service.example.json local/tts-service.json
```

Acquire the Chinese/English MeloTTS ONNX model separately from the sherpa-onnx
pretrained TTS catalog, following its license. model_dir must contain
model.int8.onnx, lexicon.txt, tokens.txt, date.fst, number.fst, phone.fst and
new_heteronym.fst. The repository does not distribute model weights.
For espeak-ng, install the system libespeak-ng1 and espeak-ng-data packages;
that engine does not require ONNX weights. Font generation uses Pillow but
TTS runtime does not.

Edit local/tts-service.json. Relative paths are relative to the project root.
Keep the configured virtualenv interpreter path rather than resolving its
symlink to a different interpreter.

| Setting | Meaning |
| --- | --- |
| board_ip | Board IPv4 address used for route selection |
| relay | Enable the Windows-to-WSL relay |
| bind / public_host | Optional explicit Linux bind/public address |
| public_base | Board-reachable HTTPS origin, such as https://tts.example.net |
| ca_file | Optional issuing CA in PEM format for the manager health check |
| manage_device | Configure the HTTPS URL over UART after endpoint checks |
| windows_python | Windows Python launcher; defaults to /mnt/c/Windows/py.exe |
| threads | Neural CPU threads; default 2 |
| neural_speed | Neural speech speed; default 0.85 |
| sentence_pause | Sentence silence in seconds; default 0.35 |
| comma_pause | Comma/list/colon silence in seconds; default 0.2 |
| dash_pause | Dash silence in seconds; default 0.28 |

Pauses accept values from 0 to 2 seconds. Sentence boundaries include CJK/full
stop punctuation, question/exclamation marks, semicolons, ellipses and newlines.
Keep closing quotes with their sentence. Phrase pauses also apply inside a
merged download segment. Decimal numbers, times, thousands separators, numeric
ranges and single English hyphens do not introduce unwanted phrase boundaries.

In WSL mode the manager uses Windows Find-NetRoute to choose an address toward
the board, discovers the WSL address and starts tts_relay.py. Do not hardcode a
transient WSL IP. In direct Linux mode it selects the route toward board_ip
unless explicit addresses are provided. Update board_ip after network changes.

## HTTPS endpoint

Run the HTTP service on loopback behind a TLS reverse proxy on the same
computer. For example, configure a LAN DNS name for the proxy, give it a
certificate whose SAN matches that name, and forward `/health`, `/tts`,
`/tts/next/*` and `/audio/*` to `127.0.0.1:8765`. Allow up to 300 seconds for
a synthesis response. Set `public_base` to the proxy's HTTPS origin so the
server returns HTTPS audio and continuation URLs on that same origin.

For a private CA, set `ca_file` to the issuing CA certificate in PEM format
for the manager's health check. From the `bouffalo/` directory, generate the
ignored firmware header from the same certificate:

```sh
python3 - local/ca.pem <<'PY'
import json
import sys
from pathlib import Path

pem = Path(sys.argv[1]).read_text(encoding="ascii")
Path("private_ca.h").write_text(
    "#pragma once\n#define MUSE_PRIVATE_CA_PEM " + json.dumps(pem) + "\n",
    encoding="ascii",
)
PY
```

The firmware checks for the `MUSE_PRIVATE_CA_PEM` macro at compile time.
Rebuild and flash the board after changing the CA. Keep the server private
key on the proxy. The board verifies the certificate and endpoint name.
If using the TCP relay, keep its HTTP backend within the trusted host or network
and expose the HTTPS proxy to the board.

Set the endpoint locally using `MUSE_TTS_URL` or `muse_tts_config URL 1`.
Existing settings from firmware that accepted remote endpoint changes are
ignored. Re-enter the HTTPS URL after updating.

## Service lifecycle

```sh
python3 tools/tts_service.py start --config local/tts-service.json
python3 tools/tts_service.py status --config local/tts-service.json
python3 tools/tts_service.py check --config local/tts-service.json
python3 tools/tts_service.py restart --config local/tts-service.json
python3 tools/tts_service.py stop --config local/tts-service.json
```

The configured state directory holds private runtime state and process logs.
Repeated start does not create duplicate services. check succeeds only after
the manager, service endpoint, public endpoint and requested board configuration
are healthy. Logs do not record speech text or Muse credentials.

The manager checks routes approximately every 15 seconds, rebuilds endpoints
when addresses change and configures the board after health checks. Failed or
busy UART updates remain pending for retry. Configuration uses the normal
muse_tts_config URL [0|1] command; it does not require the bench CLI. Close other
serial readers while configuring. With manage_device=false, configure the
endpoint yourself. Service/relay children are restarted after unexpected exit.

The relay idle timeout is 330 seconds, covering the firmware's 300-second
synthesis budget. Relay shutdown uses a shared stop file; failed shutdown is
reported instead of being treated as success. Stopping the service does not
erase board configuration: text replies remain available, but speech requests
fail until service restoration. Start the manager again after a computer reboot.
Restart it after editing configuration; files are not reloaded automatically.

## Requests and paging

The board requests PCM16 WAV synthesis from the configured /tts endpoint.
The server groups bounded text phrases and uses continuation tokens so the
first segment can play while the next is synthesized and prefetched.
An optional page_breaks array contains strictly increasing UTF-8 byte offsets,
excluding the final text length. No segment crosses a page boundary. Responses
include a zero-based page number; continuation state preserves that association.
The board changes its display when submitting audio, not when prefetching it.
Clients without page_breaks keep the normal segmentation behavior.

## Reusable checks

```sh
python3 -m unittest discover -s tools/tests -p 'test_tts_*.py' -v
MUSE_TTS_SLOW_TEST=1 python3 -m unittest discover -s tools/tests -p test_tts_service.py -v
```
