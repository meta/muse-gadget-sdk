#!/usr/bin/env python3
"""Manage local TTS and optional Windows/WSL relay from an ignored JSON config."""
import argparse
import contextlib
import fcntl
import ipaddress
import re
import json
import os
from pathlib import Path
import signal
import socket
import ssl
import subprocess
import sys
import time
import urllib.request
from urllib.parse import urlsplit
import uuid

ROOT = Path(__file__).resolve().parents[1]
POWERSHELL = '/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe'


def load_config(path):
    path = Path(path).resolve()
    c = json.loads(path.read_text())
    for key in ('python', 'model_dir', 'state_dir', 'ca_file'):
        if key in c:
            value = Path(c[key]).expanduser()
            # Resolving a venv's python symlink would launch the system
            # interpreter and lose the venv's neural TTS dependencies.
            c[key] = os.path.abspath(value if value.is_absolute() else ROOT / value)
    c.setdefault('engine', 'sherpa-onnx')
    c.setdefault('port', 8765)
    c.setdefault('threads', 2)
    c.setdefault('neural_speed', .85)
    c.setdefault('sentence_pause', .35)
    c.setdefault('comma_pause', .2)
    c.setdefault('dash_pause', .28)
    c.setdefault('relay', False)
    c.setdefault('manage_device', False)
    if c['engine'] not in ('sherpa-onnx', 'espeak-ng'): raise ValueError('unsupported engine')
    if not 1 <= int(c['port']) <= 65535: raise ValueError('invalid port')
    if c.get('board_ip'): ipaddress.IPv4Address(c['board_ip'])
    if c['relay'] and not c.get('board_ip'): raise ValueError('relay auto discovery needs board_ip')
    if c.get('public_base'):
        c['public_base'] = https_origin(c['public_base'])
    if c['manage_device'] and not (c.get('serial_port') and c.get('public_base')):
        raise ValueError('manage_device needs serial_port and an HTTPS public_base')
    return c


def https_origin(url):
    parsed = urlsplit(url)
    if (not url.startswith('https://') or not re.fullmatch(r'[A-Za-z0-9.-]+(?::[0-9]+)?', parsed.netloc)
            or parsed.path not in ('', '/') or '?' in url or '#' in url
            or parsed.port == 0 or any(char.isspace() for char in url)):
        raise ValueError('public_base must be an HTTPS origin')
    return url.rstrip('/')


def network(c):
    if c.get('bind') and c.get('public_host'):
        bind, public = c['bind'], c['public_host']
    else:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect((c.get('board_ip', '192.0.2.1'), 9))
            bind = s.getsockname()[0]
        public = bind
        if c['relay']:
            # board_ip was validated as IPv4; no user text is evaluated here.
            command = ('(Find-NetRoute -RemoteIPAddress ' + c['board_ip'] +
                       ' | Select-Object -First 1).IPAddress')
            public = subprocess.check_output([POWERSHELL, '-NoProfile', '-Command', command],
                                             timeout=10, text=True).strip()
    ipaddress.IPv4Address(bind); ipaddress.IPv4Address(public)
    return bind, public


def health(url, ca_file=None):
    context = ssl.create_default_context(cafile=ca_file) if url.startswith('https://') else None
    with urllib.request.urlopen(url + '/health', timeout=3, context=context) as r:
        data = json.load(r)
    if not data.get('ok'): raise RuntimeError('unhealthy TTS endpoint')
    return data


def save(path, data):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(data, indent=2) + '\n')
    temporary.chmod(0o600)
    temporary.replace(path)


def alive(pid):
    try: os.kill(int(pid), 0); return True
    except (OSError, TypeError, ValueError): return False


def managed_alive(state):
    if not alive(state.get('pid')) or state.get('phase') == 'stopped': return False
    try:
        argv = Path('/proc', str(state['pid']), 'cmdline').read_bytes().decode().split('\0')
        return (str(Path(__file__).resolve()) in argv and '_run' in argv and
                '--instance' in argv and argv[argv.index('--instance') + 1] == state.get('instance'))
    except (OSError, IndexError, UnicodeError):
        return False


def device_endpoint(c, url):
    url = https_origin(url)
    import serial
    s = serial.Serial()
    s.port = c['serial_port']; s.baudrate = c.get('baudrate', 2000000)
    s.dtr = False; s.rts = False; s.timeout = .1; s.write_timeout = 2; s.exclusive = True
    with s:
        for byte in ('\r\nmuse_tts_config ' + url + '/tts 1\r\n').encode():
            s.write(bytes([byte])); time.sleep(.008)
        end = time.monotonic() + 4
        while time.monotonic() < end:
            line = s.readline().decode(errors='replace')
            if 'MUSE TTS_CONFIG ' in line:
                result = json.loads(line.split('MUSE TTS_CONFIG ', 1)[1])
                payload = result.get('payload', {})
                if result.get('ok') and payload.get('configured') and payload.get('automatic'):
                    return
                raise RuntimeError('device rejected TTS configuration: ' + result.get('error', 'unknown error'))
    raise RuntimeError('no device configuration acknowledgement')


def windows_path(path):
    return subprocess.check_output(['wslpath', '-w', str(path)], text=True).strip()


def stop_children(children, stop_file):
    stop_file.touch()
    # Relay exits via the shared stop file; killing the WSL Windows-process
    # wrapper alone can leave its actual Windows child behind.
    for process, is_relay in children:
        if not is_relay and process.poll() is None: process.terminate()
    for process, is_relay in children:
        try: process.wait(timeout=20 if is_relay else 8)
        except subprocess.TimeoutExpired:
            if not is_relay:
                process.kill(); process.wait(timeout=5)
            else:
                raise RuntimeError('Windows relay did not acknowledge stop file')


def run(c, instance):
    state_dir = Path(c['state_dir']); state_dir.mkdir(parents=True, exist_ok=True)
    with (state_dir / 'service.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        stop = state_dir / 'stop'; stop.unlink(missing_ok=True)
        children = []; current = None; pending = False; next_network = 0
        relay_stop = state_dir / ('relay-stop-' + instance)
        state = {'pid':os.getpid(), 'instance':instance, 'phase':'starting'}
        shutting_down = False
        def terminate(signum, frame):
            nonlocal shutting_down
            shutting_down = True
        signal.signal(signal.SIGTERM, terminate); signal.signal(signal.SIGINT, terminate)
        log = (state_dir / 'children.log').open('a')
        try:
            while not shutting_down and not stop.exists():
                try:
                    if time.monotonic() >= next_network:
                        desired = network(c); next_network = time.monotonic() + 15
                    else:
                        desired = current
                    if desired != current or not children or any(p.poll() is not None for p, _ in children):
                        stop_children(children, relay_stop); children = []
                        current = None
                        bind, public = desired
                        public_url = c.get('public_base') or f'http://{public}:{c["port"]}'
                        relay_stop.unlink(missing_ok=True)
                        command = [c['python'], '-u', str(ROOT / 'tools/tts_server.py'),
                                   '--engine', c['engine'], '--bind', bind, '--port', str(c['port']),
                                   '--public-base', public_url,
                                   '--state-dir', str(state_dir / 'audio')]
                        if c['engine'] == 'sherpa-onnx':
                            command += ['--model-dir', c['model_dir'], '--threads', str(c['threads']),
                                        '--neural-speed', str(c['neural_speed']),
                                        '--sentence-pause', str(c['sentence_pause'])]
                        command += ['--comma-pause', str(c['comma_pause']), '--dash-pause', str(c['dash_pause'])]
                        clients = list(c.get('allow_clients', []))
                        if c['relay']:
                            routes = json.loads(subprocess.check_output(['ip', '-j', 'route', 'show', 'default']))
                            clients += [routes[0]['gateway']]
                        elif c.get('board_ip'): clients += [c['board_ip']]
                        for client in set(clients): command += ['--allow-client', client]
                        children.append((subprocess.Popen(command, stdout=log, stderr=log), False))
                        if c['relay']:
                            command = [c.get('windows_python', '/mnt/c/Windows/py.exe'), '-3',
                                       windows_path(ROOT / 'tools/tts_relay.py'), '--bind', public,
                                       '--port', str(c['port']), '--target', bind,
                                       '--target-port', str(c['port']), '--stop-file', windows_path(relay_stop)]
                            children.append((subprocess.Popen(command, stdout=log, stderr=log), True))
                        current = desired; pending = c['manage_device']
                        state.update(local_url=f'http://{bind}:{c["port"]}',
                                     public_url=public_url, server_pid=children[0][0].pid)
                        print(json.dumps({'event':'started', 'endpoint':state['public_url']}), flush=True)
                    local = health(state['local_url']); remote = health(state['public_url'], c.get('ca_file'))
                    expected = 'sherpa-onnx-melo' if c['engine'] == 'sherpa-onnx' else 'espeak-ng'
                    if local.get('engine') != expected or remote.get('engine') != expected:
                        raise RuntimeError('endpoint does not match the configured engine')
                    if any(p.poll() is not None for p, _ in children):
                        raise RuntimeError('managed child exited during startup')
                    if pending:
                        device_endpoint(c, state['public_url']); pending = False
                    state.update(phase='running', health=remote, device_update_pending=pending, error='')
                except Exception as e:
                    state.update(phase='retrying', error=type(e).__name__ + ': ' + str(e), device_update_pending=pending)
                state['updated_at'] = time.time(); save(state_dir / 'state.json', state)
                for _ in range(20):
                    if stop.exists() or shutting_down: break
                    time.sleep(.25)
        finally:
            try:
                stop_children(children, relay_stop)
            except Exception as e:
                state.update(phase='stop_failed', error=type(e).__name__ + ': ' + str(e))
                raise
            else:
                state.update(phase='stopped', error='')
            finally:
                log.close()
                state['updated_at'] = time.time()
                save(state_dir / 'state.json', state)


def status(c):
    p = Path(c['state_dir']) / 'state.json'
    state = json.loads(p.read_text()) if p.exists() else {'phase':'not_started'}
    state['process_alive'] = managed_alive(state)
    for label in ('local_url', 'public_url'):
        if label in state:
            try: state[label + '_health'] = health(state[label], c.get('ca_file'))
            except Exception as e: state[label + '_health'] = {'ok':False, 'error':type(e).__name__}
    return state


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action', choices=('start', 'stop', 'restart', 'status', 'check', '_run'))
    p.add_argument('--config', required=True, type=Path)
    p.add_argument('--instance', default='')
    args = p.parse_args(); c = load_config(args.config)
    directory = Path(c['state_dir']); directory.mkdir(parents=True, exist_ok=True); directory.chmod(0o700)
    if args.action == '_run': run(c, args.instance); return
    if args.action in ('status', 'check'):
        state = status(c); print(json.dumps(state, indent=2))
        if args.action == 'check' and not (state.get('process_alive') and state.get('phase') == 'running'
                and all(state.get(k + '_health', {}).get('ok') for k in ('local_url', 'public_url'))):
            raise SystemExit(1)
        return
    with (directory / 'control.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        state = status(c)
        if args.action in ('stop', 'restart') and state.get('process_alive'):
            (directory / 'stop').touch()
            end = time.monotonic() + 45
            while time.monotonic() < end:
                state = status(c)
                if state.get('phase') == 'stopped': break
                if state.get('phase') == 'stop_failed' or not state.get('process_alive'):
                    raise SystemExit('service stop failed; inspect its log')
                time.sleep(.25)
            else: raise SystemExit('service did not stop; inspect its log')
        if args.action in ('start', 'restart') and not status(c).get('process_alive'):
            instance = uuid.uuid4().hex
            with (directory / 'service.log').open('a') as log:
                process = subprocess.Popen([sys.executable, str(Path(__file__).resolve()), '_run',
                    '--config', str(args.config.resolve()), '--instance', instance],
                    stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=True)
            end = time.monotonic() + 60
            while time.monotonic() < end:
                state = status(c)
                if state.get('instance') == instance and state.get('phase') == 'running': break
                if process.poll() is not None: raise SystemExit('service exited; inspect service.log')
                time.sleep(.5)
            else: raise SystemExit('service is still retrying; inspect status and logs')
        print(json.dumps(status(c), indent=2))


if __name__ == '__main__':
    main()
