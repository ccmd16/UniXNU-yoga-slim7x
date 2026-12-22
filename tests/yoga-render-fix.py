#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the staged NIR callback with a host half arithmetic model."""
import os
from pathlib import Path
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]).resolve()
repo = Path(__file__).resolve().parents[1]
patch = runpy.run_path(str(repo / "scripts/yoga_render_fix.py"))["patch"]
air = Path("cpp/air-to-nir")
ir = air / "src/ir3_pipeline.cpp"
header = air / "include/air_to_nir/air_to_nir_cabi.h"
with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    for rel in (ir, header):
        (root / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source / rel, root / rel)
    patch(root)
    files = [(root / rel).read_bytes() for rel in (ir, header)]
    patch(root)
    assert files == [(root / rel).read_bytes() for rel in (ir, header)]
    text = (root / ir).read_text()

    def extract(name, head, tail):
        assert text.count(head) == 1, head
        start = text.index(head)
        (root / (name + ".inc")).write_text(text[start:text.index(tail, start)] + "\n")

    extract("widen", "static bool widen_half_vector_norm(", "// v325: Fold duplicate EFU pairs")
    extract("dispatch", "    const bool native_frag_sqrt =", "    std::string budget_err;")
    extract("contract", "                nir_def *prod = nir_fmul(&b, x, &best_rsq->def);",
            "                nir_def_rewrite_uses(&sq->def, rep);")
    extract("report", "    if (wide_norm) refl.flags", "    const bool has_kill =")
    assert text.index("const bool wide_norm =") < text.index("if (!run_frontend_nir_passes(nir,")
    assert text.count("fold_sqrt_with_rsq(") == 3
    for var in ("nir", "fb_nir"):
        assert text.count(f"if (!native_frag_sqrt) fold_sqrt_with_rsq({var});") == 1
    exe = root / "norm"
    cxx = shlex.split(os.environ.get("CXX", "clang++"))
    subprocess.run([*cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-fno-fast-math", "-I", str(root),
                    str(Path(__file__).with_suffix(".cpp")), "-o", str(exe)], check=True)
    subprocess.run([*shlex.split(os.environ.get("YOGA_QEMU", "")), str(exe)], check=True)
