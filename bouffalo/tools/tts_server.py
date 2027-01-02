#!/usr/bin/env python3
"""Local Mandarin TTS: espeak-ng or CPU neural speech; 8 kHz PCM16 WAV."""
import argparse, array, ctypes, ctypes.util, hashlib, io, json, re, threading, time, uuid, wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


class OfflineSpeech:
    engine = 'espeak-ng'
    def __init__(self, voice='cmn', speed=170):
        library = ctypes.util.find_library('espeak-ng')
        if not library: raise RuntimeError('libespeak-ng is required (Debian/Ubuntu: libespeak-ng1 and espeak-ng-data)')
        self.lib = ctypes.CDLL(library)
        self.lib.espeak_Initialize.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_char_p, ctypes.c_int]
        self.lib.espeak_Initialize.restype = ctypes.c_int
        self.rate = self.lib.espeak_Initialize(2, 0, None, 0x8000)  # synchronous retrieval; no host playback
        if self.rate < 8000: raise RuntimeError('eSpeak data initialization failed')
        self.lib.espeak_SetVoiceByName.argtypes = [ctypes.c_char_p]
        if self.lib.espeak_SetVoiceByName(voice.encode()): raise RuntimeError('requested voice is unavailable')
        self.lib.espeak_SetParameter(1, speed, 0)
        self.lib.espeak_Synth.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_int,
                                        ctypes.c_uint, ctypes.c_uint, ctypes.c_void_p, ctypes.c_void_p]
        self.lib.espeak_Synth.restype = ctypes.c_int
        self.callback_type = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.POINTER(ctypes.c_short), ctypes.c_int, ctypes.c_void_p)
        self.callback = self.callback_type(self._capture)
        self.lib.espeak_SetSynthCallback.argtypes = [self.callback_type]
        self.lib.espeak_SetSynthCallback(self.callback)
        self.lock = threading.Lock()
        self.chunks = []; self.size = 0; self.too_long = False

    def _capture(self, samples, count, events):
        if samples and count:
            self.size += count
            if self.size > self.rate * 120:
                self.too_long = True; return 1
            self.chunks.append(ctypes.string_at(samples, count * 2))
        return 0

    def synthesize(self, text):
        if not isinstance(text, str) or not text.strip() or '\0' in text or len(text.encode()) > 2048:
            raise ValueError('text must contain 1-2048 UTF-8 bytes without NUL')
        with self.lock:
            self.chunks = []; self.size = 0; self.too_long = False
            encoded = ctypes.create_string_buffer(text.encode())
            result = self.lib.espeak_Synth(encoded, len(encoded), 0, 1, 0, 1, None, None)
            if result or self.too_long or not self.chunks: raise ValueError('speech synthesis failed or exceeds 120 seconds')
            original = array.array('h'); original.frombytes(b''.join(self.chunks))
            # Match the validated board rate; interpolation is deterministic.
            pcm = array.array('h')
            for i in range(len(original) * 8000 // self.rate):
                at, fraction = divmod(i * self.rate, 8000)
                nxt = min(at + 1, len(original) - 1)
                pcm.append(original[at] + (original[nxt] - original[at]) * fraction // 8000)
            out = io.BytesIO()
            with wave.open(out, 'wb') as w:
                w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000); w.writeframes(pcm.tobytes())
            return out.getvalue()


def speech_sentences(text):
    """Keep punctuation/closing quotes with each sentence; retain decimals."""
    boundary = re.compile(r"[\u3002\uff01\uff1f!?\uff1b;\u2026]+[\"'\u201d\u2019\u300d\u300f\uff09)\]]*|(?<!\d)\.(?!\d)[\"'\u201d\u2019\u300d\u300f\uff09)\]]*(?=\s|$)|\n+")
    parts = []; start = 0
    for match in boundary.finditer(text):
        part = text[start:match.end()].strip()
        if any(char.isalnum() for char in part): parts.append(part)
        start = match.end()
    tail = text[start:].strip()
    if any(char.isalnum() for char in tail): parts.append(tail)
    return parts


def speech_phrases(text):
    """Keep transport chunks intact, but synthesize explicit phrase pauses."""
    parts = []; start = 0
    boundary = re.compile(r'[,\uff0c\u3001:\uff1a]|[\u2014\u2013]+|--+')
    for match in boundary.finditer(text):
        # Thousands separators, times and numeric ranges are not pauses.
        if (match[0] in (',', ':', '\u2013') and match.start() > 0 and
                match.end() < len(text) and text[match.start()-1].isdigit() and
                text[match.end()].isdigit()):
            continue
        end = match.end()
        while end < len(text) and text[end] in '\"\'\u201d\u2019\u300d\u300f\uff09)]': end += 1
        part = text[start:end].strip()
        if any(char.isalnum() for char in part):
            parts.append(part); start = end
    tail = text[start:].strip()
    if any(char.isalnum() for char in tail): parts.append(tail)
    elif tail and parts: parts[-1] += tail
    return parts


def speech_pause(text, speech):
    tail = text.rstrip().rstrip('\"\'\u201d\u2019\u300d\u300f\uff09)]')
    if re.search(r'(?:[\u2014\u2013]+|--+)$', tail):
        return getattr(speech, 'dash_pause', .28)
    if re.search(r'[,\uff0c\u3001:\uff1a]$', tail):
        return getattr(speech, 'comma_pause', .2)
    return getattr(speech, 'sentence_pause', .35)


class NeuralSpeech:
    """MeloTTS Chinese/English ONNX model through sherpa-onnx, CPU only."""
    engine = 'sherpa-onnx-melo'

    def __init__(self, model_dir, threads=2, speed=.85, sentence_pause=.35, comma_pause=.2, dash_pause=.28):
        import sherpa_onnx
        import numpy as np
        from scipy.signal import resample_poly
        model_dir = Path(model_dir)
        config = sherpa_onnx.OfflineTtsConfig(
            model=sherpa_onnx.OfflineTtsModelConfig(
                vits=sherpa_onnx.OfflineTtsVitsModelConfig(
                    model=str(model_dir / 'model.int8.onnx'),
                    lexicon=str(model_dir / 'lexicon.txt'),
                    tokens=str(model_dir / 'tokens.txt')),
                num_threads=threads, provider='cpu'),
            rule_fsts=','.join(str(model_dir / name) for name in
                              ('date.fst', 'number.fst', 'phone.fst', 'new_heteronym.fst')),
            max_num_sentences=1)
        if not config.validate(): raise ValueError('invalid neural TTS model directory')
        self.tts = sherpa_onnx.OfflineTts(config)
        self.np = np; self.resample_poly = resample_poly
        if not 0 <= sentence_pause <= 2: raise ValueError('sentence pause must be 0-2 seconds')
        if not 0 <= comma_pause <= 2: raise ValueError('comma pause must be 0-2 seconds')
        if not 0 <= dash_pause <= 2: raise ValueError('dash pause must be 0-2 seconds')
        self.speed = speed; self.sentence_pause = sentence_pause; self.comma_pause = comma_pause
        self.dash_pause = dash_pause; self.lock = threading.Lock()

    def synthesize(self, text):
        from math import gcd
        if not isinstance(text, str) or not text.strip() or '\0' in text or len(text.encode()) > 2048:
            raise ValueError('text must contain 1-2048 UTF-8 bytes without NUL')
        with self.lock:
            count = 0
            rate = self.tts.sample_rate
            def limit(samples, progress):
                nonlocal count
                count += len(samples)
                return int(count <= rate * 120)
            chunks = []; total = 0
            phrases = [part for sentence in speech_sentences(text) for part in speech_phrases(sentence)]
            for index, sentence in enumerate(phrases):
                audio = self.tts.generate(sentence, sid=0, speed=self.speed, callback=limit)
                samples = self.np.asarray(audio.samples, dtype=self.np.float32)
                if not len(samples) or count > rate * 120:
                    raise ValueError('speech synthesis failed or exceeds 120 seconds')
                factor = gcd(audio.sample_rate, 8000)
                # Filter before downsampling to avoid audible aliasing.
                chunk = self.resample_poly(samples, 8000 // factor, audio.sample_rate // factor)
                if index:
                    silence = self.np.zeros(round(speech_pause(phrases[index-1], self) * 8000), dtype=self.np.float32)
                    chunks.append(silence); total += len(silence)
                chunks.append(chunk); total += len(chunk)
                if total > 8000 * 120:
                    raise ValueError('speech including pauses exceeds 120 seconds')
            if not chunks: raise ValueError('no speakable text')
            pcm = self.np.concatenate(chunks)
            pcm = self.np.round(self.np.clip(pcm, -1, 1) * 32767).astype('<i2')
            out = io.BytesIO()
            with wave.open(out, 'wb') as w:
                w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000); w.writeframes(pcm.tobytes())
            return out.getvalue()



def speech_segments(text):
    """Bound the first phrase so long answers can begin before full synthesis."""
    if not isinstance(text, str) or not text.strip() or '\0' in text or len(text.encode()) > 2048:
        raise ValueError('text must contain 1-2048 UTF-8 bytes without NUL')
    segments = []
    for sentence in speech_sentences(text):
        # Keep short comma clauses together so the neural voice retains
        # sentence prosody. Split at commas only when a segment is long.
        clauses = re.split(r'(?<=[,\uff0c\u3001:\uff1a])', sentence)
        built = []
        for clause in clauses:
            clause = clause.strip()
            while clause:
                limit = 40 if not segments else 88
                if built and len(built[-1]) + len(clause) <= limit:
                    built[-1] += clause
                    clause = ''
                    continue
                if len(clause) <= limit:
                    part, clause = clause, ''
                else:
                    prefix = clause[:limit]
                    cuts = [m.end() for m in re.finditer(r'[,\uff0c\u3001:\uff1a\s]', prefix)]
                    cut = next((n for n in reversed(cuts) if n >= limit // 2), limit)
                    part, clause = clause[:cut].strip(), clause[cut:].strip()
                if any(char.isalnum() for char in part): built.append(part)
        segments.extend(built)
    if not segments: raise ValueError('no speakable text')
    return segments


def paged_speech_segments(text, page_breaks=None):
    if page_breaks is None:
        return [(part, 0) for part in speech_segments(text)]
    # Offsets are UTF-8 bytes measured by the device's actual text renderer.
    if not isinstance(text, str) or not text.strip() or '\0' in text or len(text.encode()) > 2048:
        raise ValueError('invalid text')
    raw = text.encode()
    if (not isinstance(page_breaks, list) or len(page_breaks) > 255 or
            any(type(value) is not int for value in page_breaks) or
            any(not 0 < value < len(raw) for value in page_breaks) or
            page_breaks != sorted(set(page_breaks))):
        raise ValueError('invalid page breaks')
    parts = []; start = 0
    try:
        for page, end in enumerate([*page_breaks, len(raw)]):
            section = raw[start:end].decode('utf-8')
            if any(char.isalnum() for char in section):
                parts.extend((part, page) for part in speech_segments(section))
            start = end
    except UnicodeDecodeError as error:
        raise ValueError('page break splits UTF-8') from error
    if not parts: raise ValueError('no speakable text')
    return parts


class SegmentedSpeech:
    """One segment per request: client prefetch provides bounded overlap.

    Cancelled clients stop asking for more, so abandoned text is never eagerly
    synthesized. Continuations expire and are single-use, with no text logging.
    """
    def __init__(self, speech):
        self.speech = speech
        self.lock = threading.Lock()
        self.pending = {}

    def synthesize(self, text=None, token=None, page_breaks=None, metadata=None):
        now = time.monotonic()
        with self.lock:
            self.pending = {key:value for key,value in self.pending.items() if now-value[3] < 300}
            if token is None:
                segments, total, index = paged_speech_segments(text, page_breaks), 0, 1
            else:
                state = self.pending.pop(token, None)
                if state is None: raise ValueError('expired or consumed continuation')
                segments, total, index, _ = state
        segment, page = segments[0]
        if metadata is not None: metadata['page'] = page
        data = self.speech.synthesize(segment)
        with wave.open(io.BytesIO(data)) as audio:
            if (audio.getframerate(), audio.getnchannels(), audio.getsampwidth()) != (8000, 1, 2):
                raise ValueError('segment must be 8kHz mono PCM16')
            pcm = audio.readframes(audio.getnframes())
        remaining = segments[1:]
        if remaining:
            pause = speech_pause(segment, self.speech)
            pcm += bytes(round(pause * 8000) * 2)
        total += len(pcm) // 2
        if total > 8000 * 120: raise ValueError('speech including pauses exceeds 120 seconds')
        out = io.BytesIO()
        with wave.open(out, 'wb') as audio:
            audio.setnchannels(1); audio.setsampwidth(2); audio.setframerate(8000); audio.writeframes(pcm)
        next_token = None
        if remaining:
            with self.lock:
                # Abandoned/cancelled turns cannot prevent a new turn from
                # starting; evict oldest continuations while keeping RAM bounded.
                while len(self.pending) >= 8:
                    self.pending.pop(next(iter(self.pending)))
                next_token = uuid.uuid4().hex
                self.pending[next_token] = (remaining, total, index+1, time.monotonic())
        return out.getvalue(), next_token, index

def make_server(bind, port, public_base, state_dir, speech, allow_clients=()):
    state_dir = Path(state_dir); state_dir.mkdir(parents=True, exist_ok=True); state_dir.chmod(0o700)
    allowed = {'127.0.0.1', '::1', bind, *allow_clients}
    segmented = SegmentedSpeech(speech)
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args): pass  # audio/text URLs are not logged
        def send_bytes(self, status, data, content_type):
            self.send_response(status); self.send_header('Content-Type', content_type)
            self.send_header('Content-Length', str(len(data))); self.end_headers(); self.wfile.write(data)
        def do_GET(self):
            if self.client_address[0] not in allowed: self.send_bytes(403, b'{}', 'application/json'); return
            if self.path == '/health':
                self.send_bytes(200, json.dumps({'ok':True, 'engine':speech.engine, 'rate':8000}).encode(), 'application/json'); return
            match = re.fullmatch(r'/audio/([0-9a-f]{32})\.wav', self.path)
            path = state_dir / (match.group(1) + '.wav') if match else None
            if not path: self.send_bytes(404, b'{}', 'application/json'); return
            try: data = path.read_bytes()
            except FileNotFoundError: self.send_bytes(404, b'{}', 'application/json'); return
            self.send_bytes(200, data, 'audio/wav')
        def do_POST(self):
            if self.client_address[0] not in allowed: self.send_bytes(403, b'{}', 'application/json'); return
            continuation = re.fullmatch(r'/tts/next/([0-9a-f]{32})', self.path)
            if self.path != '/tts' and not continuation:
                self.send_bytes(404, b'{}', 'application/json'); return
            try:
                n = int(self.headers.get('Content-Length', '0'))
                if not 0 < n <= 16384: raise ValueError('invalid body size')
                self.connection.settimeout(5)
                request = json.loads(self.rfile.read(n)); text = request.get('text')
                next_token = None; index = 0
                metadata = {}
                if continuation or request.get('segmented') is True:
                    data, next_token, index = segmented.synthesize(
                        text, continuation.group(1) if continuation else None,
                        request.get('page_breaks'), metadata)
                else:
                    data = speech.synthesize(text)
                name = uuid.uuid4().hex + '.wav'; path = state_dir / name
                path.write_bytes(data); path.chmod(0o600)
                now = time.time()
                for old in state_dir.glob('*.wav'):
                    try:
                        if now - old.stat().st_mtime > 600: old.unlink(missing_ok=True)
                    except FileNotFoundError: pass  # another request cleaned it
                value = {'audio_url': public_base.rstrip('/') + '/audio/' + name,
                         'sample_rate': 8000, 'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}
                value.update(metadata)
                if next_token: value['next_url'] = public_base.rstrip('/') + '/tts/next/' + next_token
                self.send_bytes(200, json.dumps(value).encode(), 'application/json')
                print(json.dumps({'event':'synthesized','text_bytes':len(text.encode()) if isinstance(text,str) else 0,
                                  'segment':index,'audio_bytes':len(data),
                                  'sha256':value['sha256']}), flush=True)
            except (ValueError, TypeError, AttributeError, json.JSONDecodeError):
                self.send_bytes(400, b'{"error":"invalid_text"}', 'application/json')
            except (BrokenPipeError, ConnectionResetError): pass
            except RuntimeError:
                self.send_bytes(503, b'{"error":"synthesis_failed"}', 'application/json')
    server = ThreadingHTTPServer((bind, port), Handler)
    server.daemon_threads = True
    return server


if __name__ == '__main__':
    p = argparse.ArgumentParser()
    p.add_argument('--bind', default='127.0.0.1'); p.add_argument('--port', type=int, default=8765)
    p.add_argument('--public-base', required=True); p.add_argument('--state-dir', required=True)
    p.add_argument('--voice', default='cmn'); p.add_argument('--speed', type=int, default=170)
    p.add_argument('--engine', choices=('espeak-ng', 'sherpa-onnx'), default='espeak-ng')
    p.add_argument('--model-dir', help='MeloTTS ONNX directory; required for sherpa-onnx')
    p.add_argument('--threads', type=int, choices=range(1, 9), default=2)
    p.add_argument('--neural-speed', type=float, default=.85, help='neural speaking rate, 0.5-2.0')
    p.add_argument('--sentence-pause', type=float, default=.35, help='silence between neural sentences, 0-2 seconds')
    p.add_argument('--comma-pause', type=float, default=.2, help='silence after comma clauses, 0-2 seconds')
    p.add_argument('--dash-pause', type=float, default=.28, help='silence after dashes, 0-2 seconds')
    p.add_argument('--allow-client', action='append', default=[])
    args = p.parse_args()
    if args.bind in ('0.0.0.0', '::'): p.error('use a specific local interface address')
    if not 0.5 <= args.neural_speed <= 2.0: p.error('--neural-speed must be 0.5-2.0')
    if not 0 <= args.sentence_pause <= 2: p.error('--sentence-pause must be 0-2 seconds')
    if not 0 <= args.comma_pause <= 2: p.error('--comma-pause must be 0-2 seconds')
    if not 0 <= args.dash_pause <= 2: p.error('--dash-pause must be 0-2 seconds')
    if args.engine == 'sherpa-onnx' and not args.model_dir: p.error('--model-dir is required')
    speech = (NeuralSpeech(args.model_dir, args.threads, args.neural_speed, args.sentence_pause, args.comma_pause, args.dash_pause)
              if args.engine == 'sherpa-onnx' else OfflineSpeech(args.voice, args.speed))
    server = make_server(args.bind, args.port, args.public_base, args.state_dir, speech, args.allow_client)
    print(json.dumps({'event':'ready','port':server.server_port,'engine':speech.engine}), flush=True)
    try: server.serve_forever()
    finally: server.server_close()
