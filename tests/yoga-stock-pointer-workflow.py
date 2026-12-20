#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline matrix for the actual GitHub Actions job expressions; no workflow or runner dispatch."""
import ast
from itertools import product
from pathlib import Path
import re
from runpy import run_path

FLOW = (Path(__file__).resolve().parents[1] / ".github/workflows/stage1-kernel.yml").read_text()
POINTER = "refs/heads/lab/yoga-shared-legacy-pointer"
NATIVE = "refs/heads/feat/yoga83ed-tlmm-dpu-smmu"
KEYBOARD = "refs/heads/lab/yoga-native-keyboard-source"
assert NATIVE == run_path(str(Path(__file__).resolve().parents[1] / "tools/prepare-usb-root-ci.py"))["NATIVE_LINK_REF"]
assert NATIVE.removeprefix("refs/heads/") in re.search(r"^    branches: (.+)$", FLOW, re.M)[1]
assert "github.event.before" not in FLOW and "git show -s --format=%P" not in FLOW
STOCK, LINK, ESP = "pointer-stock", "pointer-link-contract", "build-stage1-esp"


# The upload must depend on the actual packer, including its link-only
# and source-audit exclusions. Never publish the entire staging directory.
steps = FLOW.split("  build-stage1-esp:", 1)[1].split("  pointer-stock:", 1)[0].split("      - name: ")[1:]
pack, = (s for s in steps if "id: pack_esp" in s)
upload, = (s for s in steps if "          name: yoga-slim7x-usb-root-esp\n" in s)
assert steps.index(pack) < steps.index(upload)
assert "tools/pack-stage1-esp.py" in pack and "--output-dir stage1-out" in pack
assert "env.YOGA_NATIVE_LINK_ONLY != 'true'" in pack and "env.YOGA_KEYBOARD_OWNED_LINK == 'true'" in pack
assert "if: steps.pack_esp.outcome == 'success'" in upload
assert "uses: actions/upload-artifact@v4" in upload and "if-no-files-found: error" in upload
assert re.findall(r"^          path: (.*)$", upload, re.M) == ["stage1-out/yoga-slim7x-usb-root-esp.zip"]
assert not any(key in FLOW for key in ("YOGA_RECIPIENT", "YOGA_EPHEMERAL_", "yoga-test-esp.py", ".sealed"))
print("PASS: publish only the verified public ESP ZIP after successful packaging")


def parse_guard(job, *, variable=False):
    if variable:
        matches = re.findall(r"^  " + re.escape(job) + r": \$\{\{ (.+) \}\}$", FLOW, re.M)
    else:
        matches = re.findall(r"^  " + re.escape(job) + r":\n    if: \$\{\{ (.+) \}\}$", FLOW, re.M)
    assert len(matches) == 1, job
    text = matches[0].replace("&&", " and ").replace("||", " or ").replace("needs.pointer-stock.", "needs.pointer_stock.")
    tree = ast.parse(re.sub(r"!(?!=)", " not ", text).strip(), mode="eval").body

    # Restricted evaluator; unknown syntax fails closed, never executes YAML.
    def execute(node, env):
        if isinstance(node, ast.BoolOp) and isinstance(node.op, (ast.And, ast.Or)):
            return (all if isinstance(node.op, ast.And) else any)(execute(c, env) for c in node.values)
        if isinstance(node, ast.UnaryOp) and isinstance(node.op, ast.Not):
            return not execute(node.operand, env)
        if isinstance(node, ast.Compare) and len(node.ops) == 1 and isinstance(node.ops[0], (ast.Eq, ast.NotEq)):
            x, y = execute(node.left, env), execute(node.comparators[0], env)
            if isinstance(x, str) and isinstance(y, str):
                x, y = x.casefold(), y.casefold()
            return x == y if isinstance(node.ops[0], ast.Eq) else x != y
        if isinstance(node, ast.Constant) and isinstance(node.value, str):
            return node.value
        if isinstance(node, (ast.Attribute, ast.Name)):
            return env[ast.unparse(node)]
        raise AssertionError(ast.dump(node))
    return lambda env: execute(tree, env)


guards = {job: parse_guard(job) for job in (STOCK, LINK, ESP)}
audit, owned, driver = (parse_guard(key, variable=True) for key in (
    "YOGA_KEYBOARD_SOURCE_AUDIT", "YOGA_KEYBOARD_OWNED_LINK", "YOGA_NATIVE_LINK_ONLY"))
count = 0
for ref, event, created, deleted, forced, mode, keyboard, profile, eligible, link_only in product(
        (POINTER, NATIVE, KEYBOARD, "refs/heads/main", "refs/heads/lab/unrelated"),
        ("push", "workflow_dispatch", "pull_request"), (False, True), (False, True), (False, True),
        ("", "off", "stock-only", "link-contract"), (False, True), ("default", "input-display-2424"),
        ("true", "false"), (False, True)):
    env = {"github.ref": ref, "github.event_name": event, "inputs.native_link_only": link_only,
           "github.event.created": created, "github.event.deleted": deleted, "github.event.forced": forced,
           "inputs.pointer_audit": mode, "inputs.keyboard_source_audit": keyboard, "inputs.boot_profile": profile,
           "needs.pointer_stock.outputs.eligible": eligible}
    push = event == "push" and not (deleted or forced)
    manual = event == "workflow_dispatch"
    pointer_dispatch = ref == POINTER and manual and not keyboard and profile == "default"
    assert guards[STOCK](env) == (ref == POINTER and push or pointer_dispatch and mode in {"stock-only", "link-contract"}), env
    assert guards[LINK](env) == (pointer_dispatch and mode == "link-contract" and eligible == "true"), env
    assert guards[ESP](env) == (ref != POINTER and mode in {"", "off"} and
                                (push or manual and (not link_only or ref == NATIVE))), env
    assert driver(env) == (ref == NATIVE and manual and link_only), env
    assert owned(env) == (ref == NATIVE or ref == KEYBOARD and event == "push"), env
    assert audit(env) == (owned(env) or manual and keyboard), env
    count += 1
print(f"PASS: {count} event/input combinations for actual stock, inert link and ESP job guards")
