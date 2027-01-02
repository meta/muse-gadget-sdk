"""Host regression: lifecycle, child recovery, venv paths and slow relay."""
import ctypes.util
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import types
import threading
import time
import unittest
from unittest.mock import patch
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import tts_service
from tts_relay import make_relay


class ServiceTests(unittest.TestCase):
    def test_configuration_uses_normal_tts_cli_and_acknowledgement(self):
        class Port:
            def __init__(self): self.data = bytearray()
            def __enter__(self): return self
            def __exit__(self, *args): pass
            def write(self, data): self.data.extend(data)
            def readline(self):
                return b'MUSE TTS_CONFIG {"ok":true,"payload":{"configured":true,"automatic":true}}\r\n'
        port = Port()
        with patch.dict(sys.modules, {'serial': types.SimpleNamespace(Serial=lambda: port)}), \
             patch('tts_service.time.sleep'):
            tts_service.device_endpoint({'serial_port':'test'}, 'https://tts.example.net:8765')
        self.assertEqual(bytes(port.data), b'\r\nmuse_tts_config https://tts.example.net:8765/tts 1\r\n')

    def test_device_configuration_requires_https_origin(self):
        self.assertEqual(tts_service.https_origin('https://tts.example.net/'),
                         'https://tts.example.net')
        for invalid in ('http://tts.example.net', 'https://owner@tts.example.net',
                        'https://tts.example.net/path', 'https://tts.example.net:65536',
                        'https://tts.example.net?', 'https://tts.example.net#'):
            with self.subTest(url=invalid), self.assertRaises(ValueError):
                tts_service.https_origin(invalid)

    def test_stale_pid_does_not_identify_an_unrelated_process(self):
        self.assertFalse(tts_service.managed_alive({'pid':os.getpid(), 'phase':'running', 'instance':'stale'}))

    def test_venv_interpreter_symlink_is_preserved(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); python = root / 'venv/bin/python'; python.parent.mkdir(parents=True)
            python.symlink_to(sys.executable)
            config = root / 'config.json'
            config.write_text(json.dumps({'python':str(python), 'state_dir':str(root / 'state')}))
            self.assertEqual(tts_service.load_config(config)['python'], str(python))

    def test_network_address_change_is_detected(self):
        c = {'relay':True, 'board_ip':'192.168.1.100'}
        with patch('tts_service.socket.socket') as socket_mock, \
             patch('tts_service.subprocess.check_output', side_effect=['192.168.1.2\n', '192.168.1.3\n']):
            socket_mock.return_value.__enter__.return_value.getsockname.return_value = ('172.20.0.2', 1234)
            self.assertEqual(tts_service.network(c), ('172.20.0.2', '192.168.1.2'))
            self.assertEqual(tts_service.network(c), ('172.20.0.2', '192.168.1.3'))

    def test_slow_relay_shutdown_has_time_to_exit(self):
        # A Windows launcher/UNC stop-file round trip can outlive the old
        # eight-second wait. Exercise a real delayed child, not a mock timer.
        with tempfile.TemporaryDirectory() as tmp:
            stop = Path(tmp) / 'stop'
            process = subprocess.Popen([sys.executable, '-c',
                'import pathlib,sys,time; p=pathlib.Path(sys.argv[1]); '
                'exec("while not p.exists(): time.sleep(.01)"); time.sleep(9)', str(stop)])
            try:
                tts_service.stop_children([(process, True)], stop)
                self.assertEqual(process.returncode, 0)
            finally:
                if process.poll() is None:
                    process.kill(); process.wait()

    @unittest.skipUnless(ctypes.util.find_library('espeak-ng'), 'espeak-ng is needed for lifecycle fixture')
    def test_lifecycle_and_child_crash_recovery(self):
        with tempfile.TemporaryDirectory() as tmp, socket.socket() as sock:
            sock.bind(('127.0.0.1', 0)); port = sock.getsockname()[1]; sock.close()
            root = Path(tmp); config = root / 'config.json'; state = root / 'state'
            config.write_text(json.dumps({'python':sys.executable, 'engine':'espeak-ng',
                'state_dir':str(state), 'bind':'127.0.0.1', 'public_host':'127.0.0.1', 'port':port}))
            def cli(action, check=True):
                return subprocess.run([sys.executable, str(tts_service.ROOT / 'tools/tts_service.py'),
                    action, '--config', str(config)], capture_output=True, text=True, check=check, timeout=90)
            try:
                first = json.loads(cli('start').stdout)
                self.assertEqual(first['pid'], json.loads(cli('start').stdout)['pid'])
                self.assertEqual(cli('check').returncode, 0)
                os.kill(first['server_pid'], signal.SIGTERM)
                end = time.monotonic() + 35
                while time.monotonic() < end:
                    current = json.loads((state / 'state.json').read_text())
                    if current.get('server_pid') != first['server_pid'] and current['phase'] == 'running': break
                    time.sleep(.2)
                else: self.fail('child was not automatically recovered')
                self.assertEqual(cli('check').returncode, 0)
                restarted = json.loads(cli('restart').stdout)
                self.assertNotEqual(first['instance'], restarted['instance'])
            finally:
                cli('stop')
            self.assertNotEqual(cli('check', check=False).returncode, 0)

    @unittest.skipUnless(os.environ.get('MUSE_TTS_SLOW_TEST') == '1', 'enable explicit 61-second relay test')
    def test_relay_survives_more_than_sixty_seconds_without_response(self):
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args): pass
            def do_GET(self):
                for _ in range(61): time.sleep(1)
                self.send_response(200); self.send_header('Content-Length', '2'); self.end_headers()
                self.wfile.write(b'OK')
        upstream = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        relay = make_relay(('127.0.0.1', 0), upstream.server_address)
        for server in (upstream, relay):
            threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with urllib.request.urlopen(f'http://127.0.0.1:{relay.server_address[1]}', timeout=80) as r:
                self.assertEqual(r.read(), b'OK')
        finally:
            for server in (relay, upstream): server.shutdown(); server.server_close()


if __name__ == '__main__':
    unittest.main()
