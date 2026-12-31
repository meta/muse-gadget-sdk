#!/usr/bin/env python3
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""Build and optionally publish a Pam puck OTA release to GitHub Releases.

Releases are semantic versions: esp32/version.txt holds MAJOR.MINOR.PATCH and
is bumped in the release PR before merge (MAJOR = pairing/NVS/OTA-incompatible,
MINOR = feature, PATCH = fix). The script reads that number, builds the
pam-puck profile with -DPROJECT_VER=<version.txt> (no SDK-token fragment) so
the embedded esp_app_desc_t.version is the clean release string, verifies no
token/Wi-Fi secrets are embedded, runs relevant host tests, writes
pam-puck-v<version>.bin and pam-puck-manifest.json locally, and prints the
exact gh command without uploading or creating a tag.

Default mode is dry-run. Pass --publish explicitly to create the GitHub
release and tag pam-puck-v<version> on the fork. After creating a new release
and verifying its uploaded assets, --publish deletes older pam-puck-*
releases and their tags so only the latest firmware release is kept in
storage; publishing a version that already exists is refused (bump
version.txt instead).
Stdlib only; does not depend on GitHub Actions.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

REPO_SLUG = "utsavdotpro/muse-gadget-sdk"
RELEASE_URL_PREFIX = f"https://github.com/{REPO_SLUG}/releases/download"
# Every OTA release is tagged and named pam-puck-vX.Y.Z. The pam-puck- prefix
# is also what the latest-only cleanup matches, so keep it.
RELEASE_TAG_PREFIX = "pam-puck-"
EXPECTED_BOARD_DEFAULT = "muse-gadget-waveshare-s3-175c"
SLOT_LIMIT_BYTES = 4 * 1024 * 1024
MIN_IMAGE_BYTES = 256
ESP_APP_DESC_MAGIC = 0xABCD5432
ESP_APP_DESC_OFFSET = 32
ESP_APP_DESC_VERSION_OFFSET = ESP_APP_DESC_OFFSET + 16
ESP_APP_DESC_VERSION_LEN = 32

VERSION_FILE_NAME = "version.txt"
RELEASE_VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")
PLACEHOLDER_VERSION = "999.0.0"

SDKCONFIG_DEFAULTS = (
    "sdkconfig.defaults;"
    "devices/sdkconfig.muse;"
    "devices/sdkconfig.muse-waveshare-s3-175c;"
    "devices/sdkconfig.pam-puck"
)

HOST_TESTS = (
    "tests/test_pam_ota.py",
    "tests/test_pam_ota_publish.py",
    "tests/test_link_ota.py",
    "tests/test_muse_stack.py",
    "tests/test_settings_honeycomb.py",
    "tests/test_version.py",
)


class PublishError(RuntimeError):
    """Raised on any preflight, config, build, test, or publish failure."""


def run_cmd(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    check: bool = True,
    capture: bool = True,
) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        text=True,
        capture_output=capture,
    )
    if check and result.returncode != 0:
        detail = (result.stderr or result.stdout or "").strip()
        raise PublishError(f"command failed ({result.returncode}): {' '.join(cmd)}\n{detail}")
    return result


def parse_release_version(text: str) -> str:
    """Return the MAJOR.MINOR.PATCH release number held in version.txt."""
    version = text.strip()
    if not RELEASE_VERSION_RE.fullmatch(version):
        raise PublishError(
            f"version.txt must hold MAJOR.MINOR.PATCH, not {version!r}"
        )
    if version == PLACEHOLDER_VERSION:
        raise PublishError(
            "version.txt holds 999.0.0, the old placeholder; give a real release number"
        )
    return version


def read_release_version(esp32_dir: Path) -> str:
    """Read the release version from <esp32>/version.txt (never from the cwd)."""
    path = esp32_dir / VERSION_FILE_NAME
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise PublishError(f"cannot read release version from {path}: {exc}") from exc
    return parse_release_version(text)


def parse_sdkconfig(text: str) -> dict[str, str]:
    values: dict[str, str] = {}
    for raw in text.splitlines():
        line = raw.strip()
        if not line:
            continue
        if line.startswith("# ") and line.endswith(" is not set"):
            key = line[2 : -len(" is not set")].strip()
            values[key] = ""
            continue
        if line.startswith("#"):
            continue
        if "=" not in line:
            continue
        key, val = line.split("=", 1)
        key = key.strip()
        val = val.strip()
        if len(val) >= 2 and val[0] == '"' and val[-1] == '"':
            val = val[1:-1]
        values[key] = val
    return values


def validate_sdkconfig(cfg: dict[str, str], expected_board: str = EXPECTED_BOARD_DEFAULT) -> str:
    """Ensure no secrets are embedded and OTA gates match pam-puck policy.

    Never includes secret config values in error messages.
    """
    for secret_key in (
        "CONFIG_GADGET_SDK_TOKEN",
        "CONFIG_HOMEHUB_WIFI_SSID",
        "CONFIG_HOMEHUB_WIFI_PASSWORD",
    ):
        val = cfg.get(secret_key, "")
        if val != "":
            raise PublishError(
                f"refusing to publish: {secret_key} is non-empty in built sdkconfig "
                "(release assets are public; keep tokens/credentials in NVS)"
            )

    if cfg.get("CONFIG_HOMEHUB_OTA_ENABLED", "") == "y":
        raise PublishError(
            "refusing to publish: CONFIG_HOMEHUB_OTA_ENABLED=y in built sdkconfig "
            "(stock/Link OTA must remain disabled on pam-puck)"
        )

    if cfg.get("CONFIG_MUSE_PAM_OTA", "") != "y":
        raise PublishError(
            "refusing to publish: CONFIG_MUSE_PAM_OTA is not enabled in built sdkconfig"
        )

    board = cfg.get("CONFIG_MUSE_DEVICE_MODEL_ID", "")
    if not board:
        raise PublishError("refusing to publish: CONFIG_MUSE_DEVICE_MODEL_ID is empty")
    if board != expected_board:
        raise PublishError(
            f"refusing to publish: CONFIG_MUSE_DEVICE_MODEL_ID={board!r} "
            f"does not match expected {expected_board!r}"
        )
    return board


def read_image_version(bin_path: Path) -> str:
    data = bin_path.read_bytes()
    size = len(data)
    if size < MIN_IMAGE_BYTES:
        raise PublishError(f"firmware binary too small ({size} bytes): {bin_path}")
    if size >= SLOT_LIMIT_BYTES:
        raise PublishError(
            f"firmware binary too large ({size} bytes >= {SLOT_LIMIT_BYTES} byte slot limit)"
        )
    (magic,) = struct.unpack_from("<I", data, ESP_APP_DESC_OFFSET)
    if magic != ESP_APP_DESC_MAGIC:
        raise PublishError(
            f"unexpected esp_app_desc_t magic 0x{magic:08x} in {bin_path} "
            f"(expected 0x{ESP_APP_DESC_MAGIC:08x})"
        )
    raw = data[
        ESP_APP_DESC_VERSION_OFFSET : ESP_APP_DESC_VERSION_OFFSET + ESP_APP_DESC_VERSION_LEN
    ]
    ver = raw.split(b"\x00", 1)[0].decode("ascii", errors="strict").strip()
    if not ver:
        raise PublishError(f"empty embedded firmware version in {bin_path}")
    return ver


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(65536):
            h.update(chunk)
    return h.hexdigest()


def build_manifest(
    *,
    board: str,
    version: str,
    git_sha: str,
    bin_size: int,
    sha256_hex: str,
) -> tuple[str, str, dict[str, object]]:
    if bin_size < MIN_IMAGE_BYTES or bin_size >= SLOT_LIMIT_BYTES:
        raise PublishError(f"invalid binary size {bin_size} (must be {MIN_IMAGE_BYTES}..{SLOT_LIMIT_BYTES - 1})")
    if not re.fullmatch(r"[0-9a-f]{64}", sha256_hex):
        raise PublishError("sha256 must be 64 lowercase hex characters")
    if not re.fullmatch(r"[0-9a-fA-F]{8,40}", git_sha):
        raise PublishError(f"invalid git_sha {git_sha!r}")
    version = parse_release_version(version)

    tag = f"{RELEASE_TAG_PREFIX}v{version}"
    filename = f"{RELEASE_TAG_PREFIX}v{version}.bin"
    url = f"{RELEASE_URL_PREFIX}/{tag}/{filename}"
    manifest: dict[str, object] = {
        "schema": 1,
        "board": board,
        "version": version,
        "git_sha": git_sha,
        "file": filename,
        "url": url,
        "sha256": sha256_hex,
        "size": bin_size,
    }
    return tag, filename, manifest


def check_git_preflight(
    repo_root: Path,
    *,
    publish: bool,
    allow_non_main: bool,
) -> str:
    if publish and allow_non_main:
        raise PublishError("--allow-non-main is only permitted for dry-run, never with --publish")

    status = run_cmd(["git", "status", "--porcelain"], cwd=repo_root).stdout.strip()
    if status:
        raise PublishError("working tree is dirty; commit or stash changes before publishing")

    run_cmd(["git", "fetch", "origin", "main"], cwd=repo_root)
    head_sha = run_cmd(["git", "rev-parse", "HEAD"], cwd=repo_root).stdout.strip()
    origin_main_sha = run_cmd(["git", "rev-parse", "origin/main"], cwd=repo_root).stdout.strip()

    if head_sha != origin_main_sha and not allow_non_main:
        raise PublishError(
            f"HEAD ({head_sha}) does not match origin/main ({origin_main_sha}); "
            "merge to main first (or pass --allow-non-main for dry-run only)"
        )
    return head_sha


def check_release_absent(repo_root: Path, tag: str) -> None:
    remote_tag = run_cmd(
        ["git", "ls-remote", "--tags", "origin", f"refs/tags/{tag}"],
        cwd=repo_root,
    ).stdout.strip()
    if remote_tag:
        raise PublishError(
            f"tag {tag} already exists on origin; bump esp32/version.txt for a new release"
        )

    gh_check = run_cmd(
        ["gh", "release", "view", tag, "--repo", REPO_SLUG],
        cwd=repo_root,
        check=False,
    )
    if gh_check.returncode == 0:
        raise PublishError(
            f"GitHub release {tag} already exists in {REPO_SLUG}; "
            "bump esp32/version.txt for a new release"
        )


def list_older_pam_releases(repo_root: Path, current_tag: str) -> list[str]:
    """Return older pam-puck-* release tags (never including current_tag)."""
    res = run_cmd(
        ["gh", "release", "list", "--repo", REPO_SLUG, "--limit", "100", "--json", "tagName"],
        cwd=repo_root,
    )
    try:
        items = json.loads(res.stdout or "[]")
    except json.JSONDecodeError as exc:
        raise PublishError(f"failed to parse gh release list output: {exc}") from exc
    if not isinstance(items, list):
        raise PublishError("unexpected gh release list output (expected JSON list)")
    older: list[str] = []
    for item in items:
        if not isinstance(item, dict):
            continue
        tag = item.get("tagName")
        if isinstance(tag, str) and tag.startswith("pam-puck-") and tag != current_tag:
            older.append(tag)
    return older


def verify_release_assets(
    repo_root: Path,
    tag: str,
    *,
    expected_bin_name: str,
    expected_bin_size: int,
    expected_manifest_name: str = "pam-puck-manifest.json",
) -> None:
    """Confirm the newly created release exists and both assets are present."""
    res = run_cmd(
        ["gh", "release", "view", tag, "--repo", REPO_SLUG, "--json", "tagName,assets"],
        cwd=repo_root,
    )
    try:
        data = json.loads(res.stdout or "{}")
    except json.JSONDecodeError as exc:
        raise PublishError(f"failed to parse gh release view output for {tag}: {exc}") from exc
    if data.get("tagName") != tag:
        raise PublishError(f"release verification failed: expected tag {tag}, got {data.get('tagName')!r}")
    assets_raw = data.get("assets")
    if not isinstance(assets_raw, list):
        raise PublishError(f"release verification failed: missing assets list for {tag}")
    assets: dict[str, int] = {}
    for a in assets_raw:
        if isinstance(a, dict) and isinstance(a.get("name"), str) and isinstance(a.get("size"), int):
            assets[a["name"]] = a["size"]
    if assets.get(expected_bin_name) != expected_bin_size:
        raise PublishError(
            f"release verification failed for {tag}: asset {expected_bin_name!r} "
            f"has size {assets.get(expected_bin_name)!r}, expected {expected_bin_size}"
        )
    if assets.get(expected_manifest_name, 0) <= 0:
        raise PublishError(
            f"release verification failed for {tag}: asset {expected_manifest_name!r} missing or empty"
        )


def delete_older_pam_releases(repo_root: Path, older_tags: list[str], current_tag: str) -> None:
    """Delete older pam-puck-* releases and their tags; raise loudly on any failure."""
    failures: list[str] = []
    for old_tag in older_tags:
        if not old_tag.startswith("pam-puck-") or old_tag == current_tag:
            continue
        res = run_cmd(
            ["gh", "release", "delete", old_tag, "--repo", REPO_SLUG, "--yes", "--cleanup-tag"],
            cwd=repo_root,
            check=False,
        )
        if res.returncode != 0:
            detail = (res.stderr or res.stdout or "").strip()
            failures.append(f"{old_tag}: {detail or f'exit {res.returncode}'}")
        else:
            print(f"Deleted old release and tag: {old_tag}")
    if failures:
        joined = "; ".join(failures)
        raise PublishError(
            f"CLEANUP FAILED after publishing {current_tag}: could not delete old release(s)/tag(s): {joined}"
        )


def format_release_notes(*, version: str, git_sha: str, size: int, sha256_hex: str) -> str:
    return (
        f"Pam puck firmware release `{version}` (semantic version from `esp32/version.txt`)\n\n"
        f"- Commit: `{git_sha}`\n"
        f"- Size: `{size}` bytes\n"
        f"- SHA-256: `{sha256_hex}`\n"
        f"- Built without embedded SDK token or Wi-Fi credentials.\n"
    )


def build_gh_command(
    *,
    tag: str,
    git_sha: str,
    version: str,
    notes: str,
    bin_path: Path,
    manifest_path: Path,
) -> list[str]:
    return [
        "gh",
        "release",
        "create",
        tag,
        "--repo",
        REPO_SLUG,
        "--target",
        git_sha,
        "--title",
        f"Pam puck {version}",
        "--notes",
        notes,
        str(bin_path),
        str(manifest_path),
    ]


def validate_image_version(version: str, expected: str) -> None:
    """Require the embedded version to be exactly the version.txt release string.

    Dev/local builds embed X.Y.Z+g<sha> (and .dirty with uncommitted changes)
    from cmake/version.cmake; those are never publishable. run_build passes
    -DPROJECT_VER=<version.txt> so a release build embeds the clean number.
    """
    if not version:
        raise PublishError(
            f"refusing to publish: embedded firmware version is empty, "
            f"expected {expected!r} from esp32/version.txt"
        )
    if version == expected:
        return
    raise PublishError(
        f"refusing to publish: embedded firmware version {version!r} does not match "
        f"esp32/version.txt ({expected!r}); bump or fix esp32/version.txt "
        "(dev builds carry +g<sha> and are not publishable)"
    )


def safe_clean_build_dir(esp32_dir: Path, build_dir: Path) -> None:
    """Remove a dedicated build directory inside esp32/ before a fresh build.

    Guards against accidental deletion outside esp32/ or of non-build paths.
    """
    esp32_resolved = esp32_dir.resolve()
    if build_dir.is_symlink():
        raise PublishError(f"refusing to remove symlink build dir: {build_dir}")
    build_resolved = build_dir.resolve()
    if build_resolved == esp32_resolved:
        raise PublishError(f"refusing to remove esp32 root directory: {build_resolved}")
    try:
        build_resolved.relative_to(esp32_resolved)
    except ValueError as exc:
        raise PublishError(
            f"refusing to clean build dir outside esp32/: {build_resolved}"
        ) from exc
    if not build_resolved.name.startswith("build-pam-puck"):
        raise PublishError(
            f"refusing to clean build dir without 'build-pam-puck' prefix: {build_resolved.name}"
        )
    if build_resolved.exists():
        shutil.rmtree(build_resolved)


def run_build(esp32_dir: Path, build_dir: Path, version: str) -> None:
    if shutil.which("idf.py") is None:
        raise PublishError(
            "idf.py not found in PATH; activate ESP-IDF v6.0.3 (export.sh) before running"
        )
    safe_clean_build_dir(esp32_dir, build_dir)
    cmd = [
        "idf.py",
        "-B",
        str(build_dir),
        "-DIDF_TARGET=esp32s3",
        f"-DPROJECT_VER={version}",
        f"-DSDKCONFIG={build_dir / 'sdkconfig'}",
        f"-DSDKCONFIG_DEFAULTS={SDKCONFIG_DEFAULTS}",
        "build",
    ]
    run_cmd(cmd, cwd=esp32_dir, capture=False)


def run_host_tests(esp32_dir: Path) -> None:
    py = sys.executable or "python3"
    for rel in HOST_TESTS:
        test_path = esp32_dir / rel
        if not test_path.exists():
            raise PublishError(f"missing required host test: {test_path}")
        run_cmd([py, "-m", "unittest", rel], cwd=esp32_dir, capture=False)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build and (with --publish) release Pam puck firmware to GitHub Releases."
    )
    parser.add_argument(
        "--publish",
        action="store_true",
        help="Actually create the GitHub release and upload assets (default: dry-run).",
    )
    parser.add_argument(
        "--allow-non-main",
        action="store_true",
        help="Allow HEAD != origin/main during dry-run testing only (never with --publish).",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=None,
        help="Dedicated publish build directory inside esp32/ (default: esp32/build-pam-puck-release; wiped before each fresh build).",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help="Output directory for manifest and copied binary (default: <build-dir>/pam-ota-release).",
    )
    parser.add_argument(
        "--skip-build",
        action="store_true",
        help="Reuse an existing build directory (dry-run convenience only; still validates sdkconfig and binary).",
    )
    args = parser.parse_args(argv)

    if args.publish and args.skip_build:
        raise PublishError("--skip-build is not permitted with --publish")

    esp32_dir = Path(__file__).resolve().parents[1]
    repo_root = esp32_dir.parent
    build_dir = (args.build_dir or (esp32_dir / "build-pam-puck-release")).resolve()
    out_dir = (args.out_dir or (build_dir / "pam-ota-release")).resolve()

    release_version = read_release_version(esp32_dir)

    head_sha = check_git_preflight(
        repo_root,
        publish=args.publish,
        allow_non_main=args.allow_non_main,
    )

    if not args.skip_build:
        run_build(esp32_dir, build_dir, release_version)

    sdkconfig_path = build_dir / "sdkconfig"
    if not sdkconfig_path.exists():
        raise PublishError(f"built sdkconfig not found: {sdkconfig_path}")
    cfg = parse_sdkconfig(sdkconfig_path.read_text(encoding="utf-8"))
    board = validate_sdkconfig(cfg)

    bin_src = build_dir / "muse-gadget.bin"
    if not bin_src.exists():
        raise PublishError(f"built firmware binary not found: {bin_src}")

    version = read_image_version(bin_src)
    validate_image_version(version, release_version)
    bin_size = bin_src.stat().st_size
    sha256_hex = sha256_file(bin_src)

    run_host_tests(esp32_dir)

    tag, filename, manifest = build_manifest(
        board=board,
        version=version,
        git_sha=head_sha,
        bin_size=bin_size,
        sha256_hex=sha256_hex,
    )

    out_dir.mkdir(parents=True, exist_ok=True)
    bin_dst = out_dir / filename
    manifest_path = out_dir / "pam-puck-manifest.json"
    shutil.copy2(bin_src, bin_dst)
    manifest_json = json.dumps(manifest, indent=2) + "\n"
    manifest_path.write_text(manifest_json, encoding="utf-8")

    notes = format_release_notes(
        version=version,
        git_sha=head_sha,
        size=bin_size,
        sha256_hex=sha256_hex,
    )
    gh_cmd = build_gh_command(
        tag=tag,
        git_sha=head_sha,
        version=version,
        notes=notes,
        bin_path=bin_dst,
        manifest_path=manifest_path,
    )

    print(f"Prepared release artifact: {bin_dst} ({bin_size} bytes)")
    print(f"Manifest written: {manifest_path}")
    print(f"Release version {release_version} from {esp32_dir / VERSION_FILE_NAME}")
    print(manifest_json, end="")

    if not args.publish:
        print("DRY RUN — nothing uploaded and no tag created.")
        print("Would run:")
        print("  " + " ".join(os.path.basename(p) if "/" in p and i >= len(gh_cmd) - 2 else repr(p) if " " in p or "\n" in p else p for i, p in enumerate(gh_cmd)))
        if shutil.which("gh") is not None:
            try:
                older = list_older_pam_releases(repo_root, tag)
            except PublishError as exc:
                print(f"WARNING: could not list existing pam-puck-* releases for dry-run cleanup preview: {exc}")
            else:
                if older:
                    print("Would delete older pam-puck-* releases and tags (after verifying new upload):")
                    for old_tag in older:
                        print(f"  - {old_tag}")
                else:
                    print("Would delete older pam-puck-* releases and tags: (none found)")
        else:
            print("Would delete older pam-puck-* releases and tags: (gh not found; skipped preview)")
        return 0

    if shutil.which("gh") is None:
        raise PublishError("gh CLI not found in PATH")
    check_release_absent(repo_root, tag)
    older_before = list_older_pam_releases(repo_root, tag)
    run_cmd(gh_cmd, cwd=repo_root, capture=False)
    print(f"Published GitHub release {tag} to {REPO_SLUG}")
    # Never delete older releases until the new release and both assets are verified present.
    verify_release_assets(
        repo_root,
        tag,
        expected_bin_name=filename,
        expected_bin_size=bin_size,
        expected_manifest_name=manifest_path.name,
    )
    print(f"Verified release assets for {tag} ({filename}, {manifest_path.name})")
    if older_before:
        delete_older_pam_releases(repo_root, older_before, tag)
    else:
        print("No older pam-puck-* releases to delete.")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except PublishError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        raise SystemExit(1)
