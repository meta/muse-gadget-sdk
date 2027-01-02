#!/usr/bin/env python3
"""TCP relay for a LAN-facing Windows Python process forwarding to WSL TTS."""
import argparse
import socket
import socketserver
import threading
from pathlib import Path


def make_relay(bind, target, idle_timeout=330):
    class Relay(socketserver.BaseRequestHandler):
        def handle(self):
            try:
                with socket.create_connection(target, timeout=10) as upstream:
                    upstream.settimeout(idle_timeout)
                    self.request.settimeout(idle_timeout)
                    def pump(src, dst):
                        try:
                            while data := src.recv(65536):
                                dst.sendall(data)
                        except OSError:
                            pass
                        finally:
                            try: dst.shutdown(socket.SHUT_WR)
                            except OSError: pass
                    thread = threading.Thread(target=pump, args=(self.request, upstream), daemon=True)
                    thread.start()
                    pump(upstream, self.request)
                    thread.join(timeout=2)
            except OSError:
                pass
    class Server(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True
    return Server(bind, Relay)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--bind', required=True)
    p.add_argument('--port', type=int, default=8765)
    p.add_argument('--target', required=True)
    p.add_argument('--target-port', type=int, default=8765)
    p.add_argument('--idle-timeout', type=float, default=330)
    p.add_argument('--stop-file', type=Path, required=True)
    args = p.parse_args()
    if args.idle_timeout < 300: p.error('relay must allow the 300-second TTS budget')
    with make_relay((args.bind, args.port), (args.target, args.target_port), args.idle_timeout) as server:
        server.timeout = .5
        print('TTS relay ready', flush=True)
        while not args.stop_file.exists():
            server.handle_request()


if __name__ == '__main__':
    main()
