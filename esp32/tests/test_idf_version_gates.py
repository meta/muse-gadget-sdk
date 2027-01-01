# Copyright (c) Meta Platforms, Inc. and affiliates.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy at http://www.apache.org/licenses/LICENSE-2.0
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""The ESP-IDF versions whose private sources the build leans on.

HACL* X25519 (components/noise_core/CMakeLists.txt) and the tunnel's lwIP
settings (main/CMakeLists.txt) apply on the versions they were checked on, and
only while those sources still hold what each needs; anywhere else the build
warns and goes on without. Both files' real CMake code runs here against a
fake ESP-IDF tree.
"""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EVEREST = "components/mbedtls/mbedtls/tf-psa-crypto/drivers/everest"
HACL_FILES = [f"{EVEREST}/{name}" for name in (
    "library/legacy/Hacl_Curve25519.c",
    "library/kremlib/FStar_UInt128_extracted.c",
    "library/kremlib/FStar_UInt64_FStar_UInt32_FStar_UInt16_FStar_UInt8.c",
    "include/tf-psa-crypto/private/everest/Hacl_Curve25519.h",
    "include/tf-psa-crypto/private/everest/kremlib.h",
    "include/tf-psa-crypto/private/everest/kremlib/FStar_UInt128.h",
    "include/tf-psa-crypto/private/everest/kremlin/internal/types.h")]
NAPT_H = "components/lwip/lwip/src/include/lwip/lwip_napt.h"
OPT_H = "components/lwip/lwip/src/include/lwip/opt.h"
IP4_C = "components/lwip/lwip/src/core/ipv4/ip4.c"
HOOK, NAPT = "  if (LWIP_HOOK_IP4_INPUT(p, inp)) {\n", "    ip_napt_recv(p, iphdr);\n"
IDF = {**dict.fromkeys(HACL_FILES, ""),
       NAPT_H: "#ifndef IP_NAPT_TIMEOUT_MS_UDP\n",
       OPT_H: "#if !defined ARP_TABLE_SIZE || defined __DOXYGEN__\n",
       IP4_C: HOOK + NAPT}
HACL = "noise:NOISE_CORE_X25519_HACL=1"
UDP = "lwip:IP_NAPT_TIMEOUT_MS_UDP=120000"
ARP = {"lwip:ARP_TABLE_SIZE=64", "main:ARP_TABLE_SIZE=64"}
GUARD = {"lwip:HOMEHUB_LWIP_NAPT_GUARD=1", "main:HOMEHUB_NAPT_INPUT_GUARD=1"}
ALL = {HACL, UDP, *ARP, *GUARD}
WARNINGS = {"NOISE_CORE_X25519_HACL:": {HACL}, "HOMEHUB_TUNNEL_UDP_IDLE_S needs": {UDP},
            "The 64-entry ARP table": ARP, "The NAPT input check": GUARD}
CHECKED = ("6.0.0", "6.0.3", "6.1.1")
UNCHECKED = ("5.5.1", "6.1.0", "6.1.2", "6.1.10", "6.2.0", "7.0.0")

STUBS = """
function(target_compile_definitions target scope)
    foreach(definition ${ARGN})
        message(STATUS "define ${target}:${definition}")
    endforeach()
endfunction()
foreach(command idf_component_register target_link_libraries target_compile_features
        target_compile_options set_source_files_properties)
    function(${command})
    endfunction()
endforeach()
set(CONFIG_NOISE_CORE_X25519_HACL y)
set(CONFIG_HOMEHUB_TUNNEL y)
set(CONFIG_HOMEHUB_TUNNEL_UDP_IDLE_S 120)
"""


@unittest.skipUnless(shutil.which("cmake"), "cmake is required")
class IdfVersionGatesTest(unittest.TestCase):
    def configure(self, version, files=IDF):
        """The definitions the two CMake files make on this ESP-IDF, and what they warn."""
        main = (ROOT / "main/CMakeLists.txt").read_text()
        tunnel = main[main.index("# Two of lwIP's compile-time defaults"):main.index("# fast_gcm.c takes over")]
        major, minor, patch = version.split(".")
        with tempfile.TemporaryDirectory() as name:
            for path, text in files.items():
                (Path(name) / path).parent.mkdir(parents=True, exist_ok=True)
                (Path(name) / path).write_text(text)
            script = Path(name) / "gates.cmake"
            script.write_text(
                STUBS + f'set(IDF_PATH "{Path(name).as_posix()}")\nset(IDF_VERSION_MAJOR {major})\n'
                f"set(IDF_VERSION_MINOR {minor})\nset(IDF_VERSION_PATCH {patch})\n"
                "set(COMPONENT_LIB noise)\n"
                f'include("{(ROOT / "components/noise_core/CMakeLists.txt").as_posix()}")\n'
                "set(COMPONENT_LIB main)\nset(lwip_lib lwip)\n" + tunnel)
            ran = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True)
        self.assertEqual(ran.returncode, 0, ran.stderr)
        defined = {line.removeprefix("-- define ") for line in ran.stdout.splitlines()
                   if line.startswith("-- define ")}
        return defined & ALL, " ".join(ran.stderr.split())

    def check(self, version, files, missing):
        defined, warned = self.configure(version, files)
        self.assertEqual(defined, ALL - missing)
        for text, needs in WARNINGS.items():
            self.assertEqual(text in warned, bool(needs & missing), warned)

    def test_checked_versions_get_every_feature_and_no_warning(self):
        for version in CHECKED:
            with self.subTest(version=version):
                self.check(version, IDF, set())

    def test_unchecked_versions_warn_and_go_without(self):
        for version in UNCHECKED:
            with self.subTest(version=version):
                self.check(version, IDF, ALL)

    def test_changed_sources_warn_on_a_checked_version_too(self):
        # The longer UDP time needs the input check as well as its own override.
        cases = [({path: None}, {HACL}) for path in HACL_FILES]
        cases += [({NAPT_H: "#define IP_NAPT_TIMEOUT_MS_UDP 2000\n"}, {UDP}), ({NAPT_H: None}, {UDP}),
                  ({OPT_H: "#define ARP_TABLE_SIZE 10\n"}, ARP), ({OPT_H: None}, ARP),
                  ({IP4_C: NAPT + HOOK}, {UDP, *GUARD}), ({IP4_C: NAPT}, {UDP, *GUARD}),
                  ({IP4_C: None}, {UDP, *GUARD})]
        for version in ("6.0.3", "6.1.1"):
            for change, missing in cases:
                with self.subTest(version=version, change=change):
                    files = {path: text for path, text in {**IDF, **change}.items() if text is not None}
                    self.check(version, files, missing)


if __name__ == "__main__":
    unittest.main()
