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

"""Unit tests for esp32/tools/publish_pam_puck.py."""

from __future__ import annotations

import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "tools/publish_pam_puck.py"

spec = importlib.util.spec_from_file_location("publish_pam_puck", SCRIPT)
assert spec and spec.loader
pub = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pub)


def _fake_bin(version: str, size: int = 1024) -> bytes:
    buf = bytearray(size)
    buf[0] = 0xE9
    struct.pack_into("<I", buf, pub.ESP_APP_DESC_OFFSET, pub.ESP_APP_DESC_MAGIC)
    vb = version.encode("ascii")
    buf[pub.ESP_APP_DESC_VERSION_OFFSET : pub.ESP_APP_DESC_VERSION_OFFSET + len(vb)] = vb
    return bytes(buf)


class PublishPamPuckTest(unittest.TestCase):
    def test_sanitize_version_and_manifest(self) -> None:
        self.assertEqual(pub.sanitize_version("1.0.0+g7c00e7ea"), "1.0.0-g7c00e7ea")
        self.assertEqual(pub.sanitize_version("1.0.0+g7c00e7ea.dirty"), "1.0.0-g7c00e7ea.dirty")
        sha = "a" * 64
        tag, filename, m = pub.build_manifest(
            board=pub.EXPECTED_BOARD_DEFAULT,
            version="1.0.0+g7c00e7ea",
            git_sha="7c00e7ea14118d485252ab3d6c952ccfb5e4ce2c",
            bin_size=1234567,
            sha256_hex=sha,
        )
        self.assertEqual(tag, "pam-puck-1.0.0-g7c00e7ea")
        self.assertEqual(filename, "pam-puck-1.0.0-g7c00e7ea.bin")
        self.assertEqual(m["schema"], 1)
        self.assertEqual(m["version"], "1.0.0+g7c00e7ea")
        self.assertEqual(
            m["url"],
            "https://github.com/utsavdotpro/muse-gadget-sdk/releases/download/"
            "pam-puck-1.0.0-g7c00e7ea/pam-puck-1.0.0-g7c00e7ea.bin",
        )
        self.assertEqual(m["sha256"], sha)
        self.assertEqual(m["size"], 1234567)

    def test_manifest_rejects_oversize_and_bad_sha(self) -> None:
        with self.assertRaises(pub.PublishError):
            pub.build_manifest(
                board=pub.EXPECTED_BOARD_DEFAULT,
                version="1.0.0",
                git_sha="7c00e7ea",
                bin_size=pub.SLOT_LIMIT_BYTES,
                sha256_hex="a" * 64,
            )
        with self.assertRaises(pub.PublishError):
            pub.build_manifest(
                board=pub.EXPECTED_BOARD_DEFAULT,
                version="1.0.0",
                git_sha="7c00e7ea",
                bin_size=1024,
                sha256_hex="bad",
            )

    def test_read_image_version(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "muse-gadget.bin"
            p.write_bytes(_fake_bin("1.0.0+g7c00e7ea", 2048))
            self.assertEqual(pub.read_image_version(p), "1.0.0+g7c00e7ea")
            p.write_bytes(b"\x00" * 512)
            with self.assertRaises(pub.PublishError):
                pub.read_image_version(p)

    def test_validate_sdkconfig_token_and_gates(self) -> None:
        good = pub.parse_sdkconfig(
            '# CONFIG_GADGET_SDK_TOKEN is not set\n'
            'CONFIG_HOMEHUB_WIFI_SSID=""\n'
            'CONFIG_HOMEHUB_WIFI_PASSWORD=""\n'
            '# CONFIG_HOMEHUB_OTA_ENABLED is not set\n'
            'CONFIG_MUSE_PAM_OTA=y\n'
            'CONFIG_MUSE_DEVICE_MODEL_ID="muse-gadget-waveshare-s3-175c"\n'
        )
        self.assertEqual(pub.validate_sdkconfig(good), "muse-gadget-waveshare-s3-175c")

        # Secret token must be refused AND never printed.
        secret = "mgst_TOPSECRET_DO_NOT_PRINT"
        bad_tok = dict(good)
        bad_tok["CONFIG_GADGET_SDK_TOKEN"] = secret
        with self.assertRaises(pub.PublishError) as ctx:
            pub.validate_sdkconfig(bad_tok)
        self.assertNotIn(secret, str(ctx.exception))

        # Wi-Fi password must be refused AND never printed.
        bad_wifi = dict(good)
        bad_wifi["CONFIG_HOMEHUB_WIFI_PASSWORD"] = "supersecretwifi"
        with self.assertRaises(pub.PublishError) as ctx:
            pub.validate_sdkconfig(bad_wifi)
        self.assertNotIn("supersecretwifi", str(ctx.exception))

        # Stock Home Link OTA enabled must be refused.
        bad_ota = dict(good)
        bad_ota["CONFIG_HOMEHUB_OTA_ENABLED"] = "y"
        with self.assertRaises(pub.PublishError):
            pub.validate_sdkconfig(bad_ota)

        # Missing MUSE_PAM_OTA must be refused.
        no_pam = dict(good)
        no_pam["CONFIG_MUSE_PAM_OTA"] = ""
        with self.assertRaises(pub.PublishError):
            pub.validate_sdkconfig(no_pam)

    def test_git_preflight_rules(self) -> None:
        with self.assertRaises(pub.PublishError):
            pub.check_git_preflight(ROOT, publish=True, allow_non_main=True)

        def fake_dirty(cmd, **_kw):
            return subprocess.CompletedProcess(cmd, 0, stdout=" M esp32/main/ota.c\n", stderr="")

        with mock.patch.object(pub, "run_cmd", side_effect=fake_dirty):
            with self.assertRaises(pub.PublishError):
                pub.check_git_preflight(ROOT, publish=False, allow_non_main=True)

        def fake_non_main(cmd, **_kw):
            if cmd[:2] == ["git", "status"]:
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if cmd[:2] == ["git", "fetch"]:
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if cmd[-1] == "HEAD":
                return subprocess.CompletedProcess(cmd, 0, stdout="1" * 40 + "\n", stderr="")
            return subprocess.CompletedProcess(cmd, 0, stdout="2" * 40 + "\n", stderr="")

        with mock.patch.object(pub, "run_cmd", side_effect=fake_non_main):
            with self.assertRaises(pub.PublishError):
                pub.check_git_preflight(ROOT, publish=False, allow_non_main=False)
            self.assertEqual(
                pub.check_git_preflight(ROOT, publish=False, allow_non_main=True),
                "1" * 40,
            )

    def test_release_absent_checks(self) -> None:
        def fake_tag_exists(cmd, **_kw):
            return subprocess.CompletedProcess(cmd, 0, stdout="abc\trefs/tags/t\n", stderr="")

        with mock.patch.object(pub, "run_cmd", side_effect=fake_tag_exists):
            with self.assertRaises(pub.PublishError):
                pub.check_release_absent(ROOT, "t")

        def fake_release_exists(cmd, **_kw):
            if cmd[:2] == ["git", "ls-remote"]:
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            return subprocess.CompletedProcess(cmd, 0, stdout="{}", stderr="")

        with mock.patch.object(pub, "run_cmd", side_effect=fake_release_exists):
            with self.assertRaises(pub.PublishError):
                pub.check_release_absent(ROOT, "t")

    def test_dry_run_writes_manifest_and_uploads_nothing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build"
            out_dir = Path(tmp) / "out"
            build_dir.mkdir()
            raw = _fake_bin("1.0.0+g77777777", 2048)
            (build_dir / "muse-gadget.bin").write_bytes(raw)
            (build_dir / "sdkconfig").write_text(
                'CONFIG_GADGET_SDK_TOKEN=""\n'
                '# CONFIG_HOMEHUB_OTA_ENABLED is not set\n'
                'CONFIG_MUSE_PAM_OTA=y\n'
                'CONFIG_MUSE_DEVICE_MODEL_ID="muse-gadget-waveshare-s3-175c"\n'
            )
            calls: list[list[str]] = []

            def fake_run(cmd, **_kw):
                calls.append(list(cmd))
                if cmd[:2] == ["git", "status"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "fetch"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "rev-parse"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="7" * 40 + "\n", stderr="")
                if cmd[:3] == ["gh", "release", "list"]:
                    return subprocess.CompletedProcess(
                        cmd,
                        0,
                        stdout=json.dumps([
                            {"tagName": "pam-puck-0.9.9-gold0000"},
                            {"tagName": "other-release-v1"},
                        ]),
                        stderr="",
                    )
                raise AssertionError(f"unexpected command: {cmd}")

            with (
                mock.patch.object(pub, "run_cmd", side_effect=fake_run),
                mock.patch.object(pub, "run_host_tests"),
            ):
                rc = pub.main([
                    "--skip-build",
                    "--allow-non-main",
                    "--build-dir", str(build_dir),
                    "--out-dir", str(out_dir),
                ])

            self.assertEqual(rc, 0)
            self.assertFalse(any(c[:3] == ["gh", "release", "create"] for c in calls))
            self.assertFalse(any(c[:3] == ["gh", "release", "delete"] for c in calls))
            manifest = json.loads((out_dir / "pam-puck-manifest.json").read_text())
            self.assertEqual(manifest["sha256"], hashlib.sha256(raw).hexdigest())
            self.assertEqual(manifest["size"], len(raw))
            self.assertTrue((out_dir / manifest["file"]).exists())

    def test_keep_only_latest_retention_and_cleanup_guards(self) -> None:
        # list_older_pam_releases ignores current tag and non-pam-puck tags.
        def fake_list(cmd, **_kw):
            return subprocess.CompletedProcess(
                cmd,
                0,
                stdout=json.dumps([
                    {"tagName": "pam-puck-1.0.1-gnew"},
                    {"tagName": "pam-puck-1.0.0-gold"},
                    {"tagName": "v1.0.0"},
                ]),
                stderr="",
            )

        with mock.patch.object(pub, "run_cmd", side_effect=fake_list):
            self.assertEqual(
                pub.list_older_pam_releases(ROOT, "pam-puck-1.0.1-gnew"),
                ["pam-puck-1.0.0-gold"],
            )

        # verify_release_assets refuses missing/wrong-size assets.
        def fake_view_bad(cmd, **_kw):
            return subprocess.CompletedProcess(
                cmd,
                0,
                stdout=json.dumps({
                    "tagName": "pam-puck-1.0.1-gnew",
                    "assets": [{"name": "pam-puck-1.0.1-gnew.bin", "size": 999}],
                }),
                stderr="",
            )

        with mock.patch.object(pub, "run_cmd", side_effect=fake_view_bad):
            with self.assertRaises(pub.PublishError):
                pub.verify_release_assets(
                    ROOT,
                    "pam-puck-1.0.1-gnew",
                    expected_bin_name="pam-puck-1.0.1-gnew.bin",
                    expected_bin_size=2048,
                )

        # delete_older_pam_releases reports failures loudly and never deletes current_tag.
        deleted: list[str] = []

        def fake_delete(cmd, **_kw):
            deleted.append(cmd[3])
            if cmd[3] == "pam-puck-0.9.0-gbad":
                return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="boom")
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

        with mock.patch.object(pub, "run_cmd", side_effect=fake_delete):
            with self.assertRaises(pub.PublishError) as ctx:
                pub.delete_older_pam_releases(
                    ROOT,
                    ["pam-puck-1.0.1-gnew", "other-tag", "pam-puck-1.0.0-gok", "pam-puck-0.9.0-gbad"],
                    "pam-puck-1.0.1-gnew",
                )
        self.assertEqual(deleted, ["pam-puck-1.0.0-gok", "pam-puck-0.9.0-gbad"])
        self.assertIn("CLEANUP FAILED", str(ctx.exception))
        self.assertIn("pam-puck-0.9.0-gbad", str(ctx.exception))

        # Full --publish flow refuses to delete older releases when asset verification fails.
        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build"
            out_dir = Path(tmp) / "out"
            build_dir.mkdir()
            raw = _fake_bin("1.0.1+gaaaaaaaa", 2048)
            (build_dir / "muse-gadget.bin").write_bytes(raw)
            (build_dir / "sdkconfig").write_text(
                'CONFIG_GADGET_SDK_TOKEN=""\n'
                '# CONFIG_HOMEHUB_OTA_ENABLED is not set\n'
                'CONFIG_MUSE_PAM_OTA=y\n'
                'CONFIG_MUSE_DEVICE_MODEL_ID="muse-gadget-waveshare-s3-175c"\n'
            )
            calls: list[list[str]] = []

            def fake_pub_verify_fail(cmd, **_kw):
                calls.append(list(cmd))
                if cmd[:2] == ["git", "status"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "fetch"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "rev-parse"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="a" * 40 + "\n", stderr="")
                if cmd[:2] == ["git", "ls-remote"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:3] == ["gh", "release", "view"] and "--json" not in cmd:
                    return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="not found")
                if cmd[:3] == ["gh", "release", "list"]:
                    return subprocess.CompletedProcess(
                        cmd, 0, stdout=json.dumps([{"tagName": "pam-puck-1.0.0-gold"}]), stderr=""
                    )
                if cmd[:3] == ["gh", "release", "create"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:3] == ["gh", "release", "view"] and "--json" in cmd:
                    return subprocess.CompletedProcess(
                        cmd, 0, stdout=json.dumps({"tagName": "pam-puck-1.0.1-gnew1234", "assets": []}), stderr=""
                    )
                raise AssertionError(f"unexpected command: {cmd}")

            with (
                mock.patch.object(pub, "run_cmd", side_effect=fake_pub_verify_fail),
                mock.patch.object(pub, "run_build"),
                mock.patch.object(pub, "run_host_tests"),
            ):
                with self.assertRaises(pub.PublishError):
                    pub.main([
                        "--publish",
                        "--build-dir", str(build_dir),
                        "--out-dir", str(out_dir),
                    ])
            self.assertFalse(any(c[:3] == ["gh", "release", "delete"] for c in calls))

            # Full --publish happy path deletes older releases ONLY after verify succeeds.
            order: list[str] = []

            def fake_pub_ok(cmd, **_kw):
                if cmd[:2] == ["git", "status"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "fetch"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "rev-parse"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="a" * 40 + "\n", stderr="")
                if cmd[:2] == ["git", "ls-remote"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:3] == ["gh", "release", "view"] and "--json" not in cmd:
                    return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="not found")
                if cmd[:3] == ["gh", "release", "list"]:
                    return subprocess.CompletedProcess(
                        cmd, 0, stdout=json.dumps([{"tagName": "pam-puck-1.0.0-gold"}]), stderr=""
                    )
                if cmd[:3] == ["gh", "release", "create"]:
                    order.append("create")
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:3] == ["gh", "release", "view"] and "--json" in cmd:
                    order.append("verify")
                    return subprocess.CompletedProcess(
                        cmd,
                        0,
                        stdout=json.dumps({
                            "tagName": "pam-puck-1.0.1-gaaaaaaaa",
                            "assets": [
                                {"name": "pam-puck-1.0.1-gaaaaaaaa.bin", "size": len(raw)},
                                {"name": "pam-puck-manifest.json", "size": 300},
                            ],
                        }),
                        stderr="",
                    )
                if cmd[:3] == ["gh", "release", "delete"]:
                    order.append(f"delete:{cmd[3]}")
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                raise AssertionError(f"unexpected command: {cmd}")

            with (
                mock.patch.object(pub, "run_cmd", side_effect=fake_pub_ok),
                mock.patch.object(pub, "run_build"),
                mock.patch.object(pub, "run_host_tests"),
            ):
                rc = pub.main([
                    "--publish",
                    "--build-dir", str(build_dir),
                    "--out-dir", str(out_dir),
                ])
            self.assertEqual(rc, 0)
            self.assertEqual(order, ["create", "verify", "delete:pam-puck-1.0.0-gold"])

    def test_validate_image_version_for_head_and_safe_clean(self) -> None:
        head = "54aab83a78a17714e8266ca422adad458abbf5d7"
        pub.validate_image_version_for_head("1.0.0+g54aab83a", head)
        pub.validate_image_version_for_head("1.0.0+g54AAB83A", head)

        for bad in (
            "",
            "1.0.0",
            "1.0.0+nogit",
            "1.0.0+gc8614ee1",
            "1.0.0+g54aab83a.dirty",
            "1.0.0+gc8614ee1.dirty",
        ):
            with self.subTest(version=bad):
                with self.assertRaises(pub.PublishError):
                    pub.validate_image_version_for_head(bad, head)

        # main() refuses stale embedded version before writing manifest or invoking gh.
        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build"
            out_dir = Path(tmp) / "out"
            build_dir.mkdir()
            (build_dir / "muse-gadget.bin").write_bytes(_fake_bin("1.0.0+gc8614ee1", 2048))
            (build_dir / "sdkconfig").write_text(
                'CONFIG_GADGET_SDK_TOKEN=""\n'
                '# CONFIG_HOMEHUB_OTA_ENABLED is not set\n'
                'CONFIG_MUSE_PAM_OTA=y\n'
                'CONFIG_MUSE_DEVICE_MODEL_ID="muse-gadget-waveshare-s3-175c"\n'
            )

            def fake_stale(cmd, **_kw):
                if cmd[:2] == ["git", "status"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "fetch"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[:2] == ["git", "rev-parse"]:
                    return subprocess.CompletedProcess(cmd, 0, stdout=head + "\n", stderr="")
                raise AssertionError(f"unexpected command: {cmd}")

            with (
                mock.patch.object(pub, "run_cmd", side_effect=fake_stale),
                mock.patch.object(pub, "run_host_tests"),
            ):
                with self.assertRaises(pub.PublishError) as ctx:
                    pub.main([
                        "--skip-build",
                        "--allow-non-main",
                        "--build-dir", str(build_dir),
                        "--out-dir", str(out_dir),
                    ])
            self.assertIn("+g54aab83a", str(ctx.exception))
            self.assertFalse((out_dir / "pam-puck-manifest.json").exists())

        # safe_clean_build_dir deletes only guarded build-pam-puck* dirs inside esp32/.
        with tempfile.TemporaryDirectory() as tmp:
            fake_esp32 = Path(tmp) / "esp32"
            fake_esp32.mkdir()
            good_dir = fake_esp32 / "build-pam-puck-release"
            good_dir.mkdir()
            (good_dir / "stale.txt").write_text("old")
            pub.safe_clean_build_dir(fake_esp32, good_dir)
            self.assertFalse(good_dir.exists())

            outside = Path(tmp) / "build-pam-puck-outside"
            outside.mkdir()
            with self.assertRaises(pub.PublishError):
                pub.safe_clean_build_dir(fake_esp32, outside)
            self.assertTrue(outside.exists())

            wrong_name = fake_esp32 / "other-dir"
            wrong_name.mkdir()
            with self.assertRaises(pub.PublishError):
                pub.safe_clean_build_dir(fake_esp32, wrong_name)
            self.assertTrue(wrong_name.exists())

            with self.assertRaises(pub.PublishError):
                pub.safe_clean_build_dir(fake_esp32, fake_esp32)

            sym = fake_esp32 / "build-pam-puck-link"
            sym.symlink_to(outside)
            with self.assertRaises(pub.PublishError):
                pub.safe_clean_build_dir(fake_esp32, sym)
            self.assertTrue(outside.exists())


if __name__ == "__main__":
    unittest.main()
