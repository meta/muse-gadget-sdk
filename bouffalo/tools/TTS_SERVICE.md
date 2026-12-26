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
| manage_device | Configure the board URL over UART after endpoint checks |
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

## HTTP and paging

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

The optional validate_tts_runtime.py and validate_tts_cancel.py tools exercise
bench firmware through UART. They write reports only to a caller-selected local
path and restore service/volume after interrupted operations. They are not a
prerequisite for ordinary App use or part of a committed test-run history.
