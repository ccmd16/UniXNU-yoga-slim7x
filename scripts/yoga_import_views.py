# SPDX-License-Identifier: MIT
"""Keep coherent imported texture views visible to IOSurface seeds and GPU write tracking."""
from pathlib import Path
import subprocess


def patch(nm: Path) -> None:
    path = Path(__file__).resolve().parents[1] / "patches/nativemetal/import-views.patch"
    cmd = ["git", "apply", "--no-index", "--whitespace=error"]
    if subprocess.run([*cmd, "--reverse", "--check", path], cwd=nm,
                      stderr=subprocess.DEVNULL).returncode == 0:
        return
    subprocess.run([*cmd, "--check", path], cwd=nm, check=True)
    subprocess.run([*cmd, path], cwd=nm, check=True)
