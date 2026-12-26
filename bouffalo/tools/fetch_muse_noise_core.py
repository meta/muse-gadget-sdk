#!/usr/bin/env python3
"""Fetch a pinned official Muse Noise core snapshot, with Git blob verification.

This is a source snapshot, not a complete SDK checkout. The firmware needs
esp32/components/noise_core, plus esp32/main/net_discovery.c for Home Link.
The destination should be outside Git tracking.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import urllib.request

REPOSITORY = 'meta/muse-gadget-sdk'
PREFIX = 'esp32/components/noise_core/'
# Home Link reuses the upstream LAN discovery implementation unmodified.
EXTRA_FILES = ('esp32/main/net_discovery.c',)


def download(url):
    request = urllib.request.Request(url, headers={'User-Agent':'Bouffalo-Muse-port'})
    with urllib.request.urlopen(request, timeout=30) as response:
        return response.read()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--revision', required=True, help='Full reviewed official commit SHA')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r'[0-9a-f]{40}', args.revision):
        parser.error('--revision must be a full lowercase commit SHA')
    tree = json.loads(download(f'https://api.github.com/repos/{REPOSITORY}/git/trees/{args.revision}?recursive=1'))
    if tree.get('truncated'):
        raise RuntimeError('GitHub tree is truncated; refusing an incomplete snapshot')
    entries = [item for item in tree['tree'] if item['type']=='blob' and
               (item['path'].startswith(PREFIX) or item['path'] in EXTRA_FILES)]
    if not entries:
        raise RuntimeError('This revision has no Noise core')
    args.output.mkdir(parents=True, exist_ok=True)

    def fetch(item):
        path = PurePosixPath(item['path'])
        if path.is_absolute() or '..' in path.parts or item.get('mode') not in ('100644', '100755'):
            raise RuntimeError('Unexpected upstream path or mode')
        destination = args.output.joinpath(*path.parts)
        # Do not follow pre-existing directories or files pointing outside the snapshot.
        if not destination.resolve().is_relative_to(args.output.resolve()):
            raise RuntimeError('Destination escapes snapshot directory')
        data = download(f'https://raw.githubusercontent.com/{REPOSITORY}/{args.revision}/{path}')
        blob_sha = hashlib.sha1(b'blob '+str(len(data)).encode()+b'\0'+data).hexdigest()
        if blob_sha != item['sha']:
            raise RuntimeError('Git blob mismatch: '+str(path))
        destination.parent.mkdir(parents=True, exist_ok=True)
        if destination.exists() and destination.read_bytes() != data:
            raise RuntimeError('Refusing to replace a different source file: '+str(path))
        destination.write_bytes(data)
        return {'path':str(path), 'git_blob':blob_sha, 'sha256':hashlib.sha256(data).hexdigest()}

    with ThreadPoolExecutor(max_workers=4) as pool:
        files = list(pool.map(fetch, entries))
    # Preserve the upstream repository license with the standalone snapshot.
    license_data = download(f'https://raw.githubusercontent.com/{REPOSITORY}/{args.revision}/LICENSE')
    license_file = args.output / 'LICENSE'
    if license_file.exists() and license_file.read_bytes() != license_data:
        raise RuntimeError('Refusing to replace a different license')
    license_file.write_bytes(license_data)
    manifest = {'repository':'https://github.com/'+REPOSITORY, 'revision':args.revision,
                'kind':'noise-core-source-snapshot', 'files':files,
                'license_sha256':hashlib.sha256(license_data).hexdigest()}
    (args.output / 'muse_noise_core_manifest.json').write_text(json.dumps(manifest, indent=2)+'\n')
    print(json.dumps({'revision':args.revision, 'verified_files':len(files), 'output':str(args.output)}))


if __name__ == '__main__':
    main()
