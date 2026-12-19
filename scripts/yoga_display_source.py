# SPDX-License-Identifier: MIT
"""Prepare the board adapter in isolation, leaving GopFramebuffer untouched."""

from hashlib import sha256
from pathlib import Path
import subprocess
import tempfile


# UniXNU/GopFramebuffer 2bb3503f0d6206a14011abe5104448e82700f19d.
# No fuzzy matches to a new layout. Review the patch on each pin update.
SOURCE = "59b4473102808d2ccf8e946d35e813e251f94c0de42fba6de97859c4b9641643"
HERE = Path(__file__).resolve().parent


def materialize(text, *, retire, provider):
    if sha256(text.encode()).hexdigest() != SOURCE:
        raise ValueError("Review Yoga display adapter against changed GopFramebuffer input")
    if provider and not retire:
        raise ValueError("IOSurface provider requires the paired display profile")
    with tempfile.TemporaryDirectory() as stage:
        path = Path(stage) / "NativeLegacyDisplay.cpp"
        path.write_bytes(text.encode())
        # Retain upstream 33e1ccbd's four queue changes on the paired profile.
        patches = (["gop-retire.patch"] if retire else []) + ["yoga-display.patch", "yoga-flip.patch"]
        if provider:
            patches.append("yoga-retirement.patch")
        for patch in patches:
            subprocess.run(["git", "apply", "--no-index", "--whitespace=error", HERE / patch],
                           cwd=stage, check=True)
        result = path.read_text()
    if provider:
        result = "#define YOGA_IOSURFACE_PROVIDER 1\n" + result
    return result
