#!/usr/bin/env python3
"""Capture core UART evidence; accepts Linux tty or Windows COM ports.

Requires pyserial. No raw credential payloads are printed or saved.
Example: python tools/core_serial.py --port /dev/ttyACM0 --seconds 90 --output local/core.log
"""
import argparse
from pathlib import Path
import re
import time
import serial


def redact(line):
    line = re.sub(r'\x1b\[[0-?]*[ -/]*[@-~]', '', line).strip()
    if 'MUSE JSON ' in line:
        return 'MUSE JSON [REDACTED]'
    line = re.sub(r'(?i)("(?:access_token|refresh_token|sdk_token|password)"\s*:\s*")[^"]*',
                  r'\1[REDACTED]', line)
    line = re.sub(r'(?i)(Exec (?:psk|password)\s+).*', r'\1[REDACTED]', line)
    line = re.sub(r'\bmgst_[A-Za-z0-9_-]+', '[SDK_TOKEN_REDACTED]', line)
    line = re.sub(r'(?i)(Authorization:\s*(?:Bearer\s+)?).*', r'\1[REDACTED]', line)
    return line


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True)
    parser.add_argument('--baud', type=int, default=2000000)
    parser.add_argument('--seconds', type=float, default=90)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--command', action='append', default=[],
                        help='UART command sent once at capture start; repeatable (for example reboot)')
    args = parser.parse_args()
    if args.seconds <= 0:
        parser.error('--seconds must be positive')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    connection = serial.Serial(port=None, baudrate=args.baud, timeout=.2, write_timeout=2)
    connection.dtr = False
    connection.rts = False
    connection.port = args.port
    connection.open()
    pending = b''
    started = time.monotonic()
    deadline = started + args.seconds
    next_status = 0
    try:
        with args.output.open('w', encoding='utf-8') as output:
            args.output.chmod(0o600)
            for command in args.command:
                if '\r' in command or '\n' in command or len(command.encode()) > 1000:
                    raise ValueError('UART command must fit one shell line')
                connection.write(command.encode()+b'\r\n')
                connection.flush()
            while time.monotonic() < deadline:
                if time.monotonic() >= next_status:
                    connection.write(b'\r\nmuse_status\r\n')
                    next_status = time.monotonic() + 20
                pending += connection.read(8192)
                lines = pending.split(b'\n')
                pending = lines.pop()[-16384:]
                for raw in lines:
                    line = redact(raw.decode(errors='replace'))
                    if not line:
                        continue
                    output.write(f'[{time.monotonic()-started:9.3f}s] '+line + '\n')
                    output.flush()
                    if any(key in line for key in ('MUSE ', 'assert', 'fault', 'Fault', 'overflow')):
                        print(line, flush=True)
    finally:
        connection.close()


if __name__ == '__main__':
    main()
