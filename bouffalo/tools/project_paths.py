"""Resolve paths for the Bouffalo port within Muse SDK."""
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def external_path(variable, default):
    value = os.environ.get(variable)
    return Path(value).expanduser().resolve() if value else default.resolve()


MUSE_SDK_ROOT = ROOT.parent
BOUFFALO_SDK_ROOT = external_path("BL_SDK_BASE", MUSE_SDK_ROOT.parent / "bouffalo_sdk_public")
