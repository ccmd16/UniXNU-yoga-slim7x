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
NATIVE = "refs/heads/codex/yoga-83ed-gpio67-mdss"
RELEASE = "refs/heads/codex/yoga-83ed-input-lifecycle"
RELEASE_BASE = "2438f435fc2202c5f31c13b6185d2482ade2ee9d"
NATIVE_BASE = run_path(str(Path(__file__).resolve().parents[1] / "tools/prepare-usb-root-ci.py"))["NATIVE_LINK_BASE"]
BASE = "9da5cfcaedfc886fd39e04721829919ad803f701"
STOCK, LINK, ESP = "pointer-stock", "pointer-link-contract", "build-stage1-esp"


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
for ref, event, before, created, deleted, forced, mode, keyboard, profile, eligible in product(
        (POINTER, NATIVE, RELEASE, "refs/heads/main", "refs/heads/lab/unrelated"),
        ("push", "workflow_dispatch", "pull_request"),
        (NATIVE_BASE, RELEASE_BASE, BASE, "7444b6dc53c23932370f5369631f7144fd2ae24e",
         "575316d7fcd9a7626761dfa943e5f9cc907f3edb", "cfa4afed9584eba47ae20ebfd7583297cc91acc1",
         "0"*40, "f"*40), (False, True), (False, True), (False, True),
        ("", "off", "stock-only", "link-contract"), (False, True), ("default", "input-display-2424"),
        ("true", "false")):
    env = {"github.ref": ref, "github.event_name": event, "github.event.before": before,
           "github.event.created": created, "github.event.deleted": deleted, "github.event.forced": forced,
           "inputs.pointer_audit": mode, "inputs.keyboard_source_audit": keyboard, "inputs.boot_profile": profile,
           "needs.pointer_stock.outputs.eligible": eligible}
    manual = ref == POINTER and event == "workflow_dispatch" and not keyboard and profile == "default"
    once = ref == POINTER and event == "push" and before == BASE and not (created or deleted or forced)
    assert guards[STOCK](env) == (once or manual and mode in {"stock-only", "link-contract"}), env
    assert guards[LINK](env) == (manual and mode == "link-contract" and eligible == "true"), env
    if ref == POINTER:
        assert not guards[ESP](env), env
    assert driver(env) == (ref == NATIVE), env
    if ref == RELEASE:
        pinned = event == "push" and before == RELEASE_BASE and not (created or deleted or forced)
        assert guards[ESP](env) == (pinned and mode in {"", "off"}), env
        assert owned(env) == pinned, env
        assert audit(env) == (pinned or event == "workflow_dispatch" and keyboard), env
        assert not driver(env), env
    if ref == NATIVE:
        pinned = event == "push" and before == NATIVE_BASE and not (created or deleted or forced)
        assert guards[ESP](env) == (pinned and mode in {"", "off"}), env
        assert owned(env) == pinned, env
        assert audit(env) == (pinned or event == "workflow_dispatch" and keyboard), env
    count += 1
print(f"PASS: {count} event/input combinations for actual stock, inert link and ESP job guards")
