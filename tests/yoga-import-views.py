#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise real NativeMetal lease collection with MockXnuTransport, before and after staging."""
import argparse
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile


PROBE = r'''
#[cfg(test)]
#[test]
fn yoga_import_views() {
    use backend_xnu_adreno::abi::{access_flags, manifest_flags, params_flags};
    use backend_xnu_adreno::transport::MockXnuTransport;
    let patched = std::env::var("YOGA_PATCHED").unwrap() == "1";
    let pinned = std::env::var("YOGA_PINNED").unwrap() == "1";
    for (mode, flex) in ["coherent", "wc", "explicit"].into_iter().flat_map(|m| [(m, false), (m, true)]) {
        let mut mock = MockXnuTransport::default();
        mock.params_flags |= params_flags::SUBMIT_MANIFEST | params_flags::SUBMIT_MANIFEST_SEED;
        if flex { mock.params_flags |= params_flags::SUBMIT_MANIFEST_FLEX; }
        if mode == "coherent" {
            mock.params_flags |= params_flags::IMPORT_RW_COHERENT;
        } else if mode == "wc" {
            mock.params_flags |= params_flags::IMPORT_UNCACHED_PROBE;
            mock.mock_import_is_uncached = true;
        }
        let backend = XnuAdrenoBackend::new(mock, 1).unwrap();
        assert!(backend.manifest_submit_active());
        let dev = device_create_with_backend(backend);
        assert!(!dev.is_null());
        let mut bytes = vec![0u8; 8192];
        let ptr = ((bytes.as_mut_ptr() as usize + 4095) & !4095) as u64;
        let fmt = PixelFormat::Bgra8Unorm as u16;
        let ios = ResourceKind::ExternalIoSurface as u16;
        let mut root = NmV2ResourceInfo::default();
        let mut private = NmV2ResourceInfo::default();
        assert_eq!(nm_v2_resource_alloc(dev, ios, 4096, 4096, fmt, 32, 32, 128, ptr, &mut root), NM_V2_OK);
        let explicit = mode == "explicit";
        assert_eq!(root.coherency_mode, if explicit {
            CoherencyMode::HostImportExplicitMaint as u32
        } else { CoherencyMode::OwnedCoherent as u32 });
        assert_eq!(nm_v2_resource_alloc(dev, ResourceKind::Texture2D as u16,
            4096, 4096, fmt, 32, 32, 128, 0, &mut private), NM_V2_OK);
        let mut view = NmV2ResourceInfo::default();
        assert_eq!(nm_v2_resource_create_view(dev, root.token_id, root.token_generation,
            root.token_kind, root.token_flags, ResourceKind::TextureView as u16,
            0, 4096, fmt, 32, 32, 128, &mut view), NM_V2_OK);
        assert_eq!(view.token_kind, ios);
        let mut batch = core::ptr::null_mut();
        assert_eq!(nm_v2_batch_create(dev, &mut batch), NM_V2_OK);
        let mut child = NmV2ResourceInfo::default();
        assert_eq!(nm_v2_resource_create_view(dev, view.token_id, view.token_generation,
            view.token_kind, view.token_flags, ResourceKind::TextureView as u16,
            0, 4096, fmt, 32, 32, 128, &mut child), NM_V2_OK);
        assert_eq!(nm_v2_batch_blit_copy_texture(batch, view.token_id, view.token_generation,
            view.token_kind, view.token_flags, private.token_id, private.token_generation,
            private.token_kind, private.token_flags, 32, 32), NM_V2_OK);
        assert_eq!(nm_v2_batch_blit_copy_texture(batch, private.token_id, private.token_generation,
            private.token_kind, private.token_flags, child.token_id, child.token_generation,
            child.token_kind, child.token_flags, 32, 32), NM_V2_OK);
        assert_eq!(nm_v2_batch_has_write_to(dev, batch, root.token_id), 1);
        let mut ids = [0u64; 2];
        let count = nm_v2_batch_import_roots(dev, batch, ids.as_mut_ptr(), 2);
        let seed = NmV2ImportSeed { token_id: ids[0], seed: 42, reserved: 0 };
        let mut fence = 0;
        assert!(count <= 2);
        assert_eq!(nm_v2_batch_commit_with_seeds(dev, batch, &seed, count.min(1), &mut fence), NM_V2_OK);
        {
            let g = unsafe { &*dev }.inner.lock().unwrap();
            let t = g.backend.transport();
            assert_eq!(t.manifest_submit_calls, u64::from(!flex));
            assert_eq!(t.manifest_flex_submit_calls, u64::from(flex));
            assert_ne!(t.last_manifest_flags & manifest_flags::COMPLETE, 0);
            let accesses = &t.last_manifest_accesses;
            let cleans = g.telemetry.cache_clean_calls;
            println!("YOGA {mode} flex={flex} pinned={pinned} patched={patched} roots={count} accesses={accesses:?} cleans={cleans}");
            assert_eq!(g.imported_view_ids.contains(&view.token_id), explicit);
            assert_eq!(cleans, u64::from(explicit));
            assert_eq!(accesses.len(), 1);
            let write = accesses[0].2 & access_flags::WRITE != 0;
            assert_eq!(write, patched || explicit || !pinned);
            if patched || explicit {
                assert_eq!(count, 2);
                assert_eq!(ids, [root.token_id; 2]);
                assert_eq!(accesses[0].3, (1u64 << 63) | 42);
            } else {
                assert_eq!(count, 0);
                assert_eq!(accesses[0].3, 0);
            }
        }
        assert_eq!(nm_v2_wait_fence(dev, fence, 1_000_000_000), NM_V2_OK);
        nm_v2_batch_destroy(batch);
        nm_v2_device_destroy(dev);
    }
}
'''


def check(stage: Path, patched: bool):
    env = dict(os.environ, YOGA_PATCHED=str(int(patched)), NATIVE_METAL_DISABLE_FAST_PHASE3="0",
               CARGO_TARGET_DIR=str(stage / "target"), CARGO_PROFILE_TEST_DEBUG="0")
    for pin in ("0", "1"):
        env["YOGA_PINNED"] = pin
        result = subprocess.run(["cargo", "test", "--offline", "-p", "native-metal-v2-ffi", "--lib",
                                 "yoga_import_views", "--", "--exact", "--nocapture"],
                                cwd=stage, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        observed = [line for line in result.stdout.splitlines() if line.startswith("YOGA ")]
        if result.returncode or len(observed) != 6:
            raise SystemExit(result.stdout)
        print(*observed, sep="\n", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("metal", type=Path)
    original = parser.parse_args().metal.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="yoga-imports-") as directory:
        stage = Path(directory)
        members = ["schema/rust", "rust/metal-plan", "rust/backend-xnu-adreno", "rust/native-metal-v2-ffi"]
        for member in members:
            shutil.copytree(original / member / "src", stage / member / "src")
            shutil.copyfile(original / member / "Cargo.toml", stage / member / "Cargo.toml")
        manifest = (original / "Cargo.toml").read_text(encoding="utf-8")
        (stage / "Cargo.toml").write_text('[workspace]\nresolver = "2"\nmembers = ' + repr(members)
                                          + "\n" + manifest[manifest.index("[workspace.package]"):],
                                          encoding="utf-8")
        ffi = stage / "rust/native-metal-v2-ffi/src/lib.rs"
        # Exercise the same lease pinning used by the macOS fence tunnel, with the
        # ordinary host NOP submission transport. Tell retirement it was pre-pinned.
        text = ffi.read_text(encoding="utf-8")
        for old, new in (
                ("let pin_in_phase1 = false;",
                 'let pin_in_phase1 = std::env::var("YOGA_PINNED").unwrap() == "1";'),
                ("\n                Ok(f) => (f, false),", "\n                Ok(f) => (f, pin_in_phase1),")):
            if text.count(old) != 1:
                raise ValueError("Review changed NativeMetal host test pinning")
            text = text.replace(old, new)
        ffi.write_text(text, encoding="utf-8")
        with ffi.open("a", encoding="utf-8") as out:
            out.write(PROBE)
        check(stage, False)
        patch = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/yoga_import_views.py"))["patch"]
        patch(stage)
        once = ffi.read_bytes()
        patch(stage)
        if once != ffi.read_bytes():
            raise ValueError("Import view patch is not idempotent")
        check(stage, True)
        print("PASS Yoga import roots and write manifests, methods 19/21, coherent/WC/explicit, upstream vs staged")


if __name__ == "__main__":
    main()
