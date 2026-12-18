"""Prepare compiler inputs only, from the pinned UniXNU checkout (cwd)."""
import json
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path.cwd() / "scripts"))
from unixnu import cli, kernel, patches, toolchain


def ready(tree):
    obj = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    framework = tree / ".cache/fakeroot/System/Library/Frameworks/Kernel.framework/Versions/A"
    if not any((framework / d / "kern/clock.h").is_file() for d in ("Headers", "PrivateHeaders")):
        print("Kernel framework clock.h missing")
        return False
    for leaf in ("osfmk/DEVELOPMENT/startup.o.json", "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"):
        try:
            record = json.loads((obj / leaf).read_text().strip().rstrip(","))
        except (OSError, ValueError) as exc:
            print(f'{leaf}: {exc}')
            return False
        if not isinstance(record, dict) or not record.get("arguments"):
            print(f'{leaf}: missing compiler arguments')
            return False
    return True


def main():
    ctx = cli.Context(cli.parser().parse_args(["build", "kernel", "--skip-prelink"]))
    ctx.refuse_example()
    ctx.need_config()
    if ready(ctx.tree):
        print("Reusing native C and C++ compile records and kernel headers.")
        return
    modules = cli.prepare(ctx, ["kernel"])
    kernel.preflight(ctx)
    with toolchain.environment(ctx):
        env = dict(os.environ, ZERO_AR_DATE="1", JOBS=str(ctx.jobs))
        env.update(kernel.xnu_env(ctx))
        env.update(kernel.version_env(modules, ctx))
        if ctx.schema_version == 2:
            env["UNIXNU_PATCH_LIST"] = str(patches.prepare(ctx, modules, env=env))
            generated = ctx.tree / "build/generated"
            generated.mkdir(parents=True, exist_ok=True)
            env["UNIXNU_GENERATED_DIR"] = str(generated)
        # As in kernel.build, bootstrap intentionally omits device archives.
        # A final link failure is expected. Only compiler inputs are consumed.
        env.update(XNU_BOOT_PROGRESS="0", XNU_BOOTSTRAP="1")
        try:
            kernel.run(["bash", ctx.tree / "scripts/build-xnu-4k-baseline.sh"],
                       cwd=ctx.tree, env=env, log_file=ctx.logs / "kernel-bootstrap.log")
        except kernel.Error:
            if not ready(ctx.tree):
                raise
            print("Bootstrap stopped after producing compiler inputs. No linked kernel.")
    if not ready(ctx.tree):
        raise SystemExit("Missing XNU compile records or kernel headers after bootstrap")


if __name__ == "__main__":
    main()
