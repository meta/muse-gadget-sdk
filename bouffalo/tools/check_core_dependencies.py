#!/usr/bin/env python3
"""Read-only verification of the clean committed SDK dependencies used by the supported builds."""
import argparse
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def git(directory, *args):
    return subprocess.check_output(['git', '-C', str(directory), *args], text=True).strip()


def inspect_dependencies(sdk, baseline):
    """Verify the public SDK checkout without changing the working tree."""
    if (baseline.get('format_version') != 3 or 'required_patches' in baseline
            or not re.fullmatch(r'[0-9a-f]{40}', baseline.get('revision', ''))):
        return ['Expected a public SDK commit (format version 3)']
    errors = []
    try:
        if Path(git(sdk, 'rev-parse', '--show-toplevel')).resolve() != sdk.resolve():
            return ['Expected the SDK repository root']
        if git(sdk, 'rev-parse', 'HEAD') != baseline['revision']:
            errors.append('SDK revision differs from the pinned commit')
        if git(sdk, 'diff', '--name-only'):
            errors.append('Unstaged SDK edits present')
        if git(sdk, 'diff', '--cached', '--name-only'):
            errors.append('Staged SDK edits present')
    except (subprocess.CalledProcessError, OSError) as error:
        errors.append('Cannot inspect SDK: ' + str(error))
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root', type=Path, required=True)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    baseline = json.loads((ROOT / 'SDK_CORE_BASELINE.json').read_text())
    errors = inspect_dependencies(args.sdk_root.resolve(), baseline)
    report = {'result': 'FAIL' if errors else 'PASS',
              'revision': baseline.get('revision'), 'errors': errors,
              'scope': 'SDK commit and tracked files only'}
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report))
    raise SystemExit(bool(errors))


if __name__ == '__main__':
    main()
