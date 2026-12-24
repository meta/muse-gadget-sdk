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

"""The SenseCAP Watcher's software echo cancellation overlays and how board.sh loads them."""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def read(*parts):
    return ROOT.joinpath(*parts).read_text()


def value(text, key):
    match = re.search(rf"(?m)^CONFIG_{key}=(.*)$", text)
    return match.group(1) if match else None


class WatcherSoftwareAecTest(unittest.TestCase):
    def test_the_overlay_turns_on_calls_and_the_canceller_with_the_measured_delay(self):
        overlay = read("devices", "sdkconfig.muse-sensecap-watcher-aec")
        self.assertEqual(value(overlay, "MUSE_REALTIME_VOICE"), "y")   # the canceller is part of live calls
        self.assertEqual(value(overlay, "MUSE_VOICE_SOFTWARE_AEC"), "y")
        self.assertEqual(value(overlay, "MUSE_VOICE_AEC_REF_DELAY_CHUNKS"), "2")   # 40 ms, measured on the Watcher
        # A board overlay sets a target; this one is stacked on the Watcher's, so it sets none.
        self.assertNotIn("CONFIG_IDF_TARGET", overlay)

    def test_it_is_opt_in_and_only_this_overlay_enables_it(self):
        kconfig = read("components", "muse", "Kconfig")
        block = kconfig[kconfig.index("config MUSE_VOICE_SOFTWARE_AEC") :]
        block = block[: block.index("help")]
        self.assertIn("default n", block)
        enabling = sorted(p.name for p in (ROOT / "devices").glob("sdkconfig.*")
                          if value(p.read_text(), "MUSE_VOICE_SOFTWARE_AEC") == "y")
        self.assertEqual(enabling, ["sdkconfig.muse-sensecap-watcher-aec"])
        for defaults in ROOT.glob("sdkconfig.defaults*"):
            self.assertNotIn("CONFIG_MUSE_VOICE_SOFTWARE_AEC", defaults.read_text())

    def test_with_the_wake_word_the_wifi_buffers_give_link_its_dma_floor_back(self):
        # The runner and the canceller together leave Link under the 16 KB of DMA RAM it waits for before
        # link.register (noise_tunnel_internal.h); fewer static TX buffers return 1.6 KB each.
        floor_kb = int(re.search(r"NOISE_TX_DMA_RESERVE_BYTES \((\d+) \* 1024\)",
                                 read("main", "noise_tunnel_internal.h")).group(1))
        self.assertEqual(floor_kb, 16)
        board = int(value(read("devices", "sdkconfig.muse-sensecap-watcher"), "ESP_WIFI_STATIC_TX_BUFFER_NUM"))
        combined = read("devices", "sdkconfig.muse-sensecap-watcher-wakeword-aec")
        buffers = int(value(combined, "ESP_WIFI_STATIC_TX_BUFFER_NUM"))
        self.assertLess(buffers, board)
        self.assertGreaterEqual(buffers, 3)   # what was run: voice over the tunnel and the call's audio with 3
        self.assertNotIn("CONFIG_IDF_TARGET", combined)
        # The canceller's own overlay leaves the Wi-Fi buffers alone: without the runner it needs no more room.
        self.assertIsNone(value(read("devices", "sdkconfig.muse-sensecap-watcher-aec"), "ESP_WIFI_STATIC_TX_BUFFER_NUM"))

    def test_board_sh_loads_them_for_wifi_profiles_after_the_wake_word(self):
        script = read("tools", "muse", "board.sh")
        aec = script[script.index('if [ -n "${MUSE_AEC:-}" ]; then') :]
        aec = aec[: aec.index("\nfi\n")]
        self.assertIn('[ -f "devices/sdkconfig.muse-$profile-aec" ]', aec)   # a board without one is refused
        self.assertIn('[ -z "${gadget:-}" ] && [ -z "${extra:-}" ]', aec)   # the BLE profiles have their own calls
        self.assertIn("B=$B-aec", aec)
        self.assertLess(aec.index("devices/sdkconfig.muse-$profile-aec"),
                        aec.index("devices/sdkconfig.muse-$profile-wakeword-aec"))
        self.assertIn('[ -n "${MUSE_WAKEWORD:-}" ] && [ -f "devices/sdkconfig.muse-$profile-wakeword-aec" ]', aec)
        self.assertLess(script.index('if [ -n "${MUSE_WAKEWORD:-}" ]; then'),
                        script.index('if [ -n "${MUSE_AEC:-}" ]; then'))


if __name__ == "__main__":
    unittest.main()
