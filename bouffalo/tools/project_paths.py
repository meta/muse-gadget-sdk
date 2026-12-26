"""Resolve external dependencies for nested and standalone Muse checkouts."""
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def external_path(variable, default):
    value = os.environ.get(variable)
    return Path(value).expanduser().resolve() if value else default.resolve()


NESTED_IN_MUSE = (ROOT.parent / "esp32/components/noise_core/src/ClientSession.cpp").is_file()
WORKSPACE = ROOT.parent.parent if NESTED_IN_MUSE else ROOT.parent
MUSE_SDK_ROOT = external_path("MUSE_SDK_ROOT", ROOT.parent if NESTED_IN_MUSE else WORKSPACE / "muse-gadget-sdk")
BOUFFALO_SDK_ROOT = external_path("BL_SDK_BASE", WORKSPACE / "bouffalo_sdk_public")
