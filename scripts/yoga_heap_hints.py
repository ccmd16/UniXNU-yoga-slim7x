# SPDX-License-Identifier: MIT
"""Carry NativeMetal heap texture aliasing into the X1-85 PM4 resource hints."""
from pathlib import Path

ANCHOR = '''            let mut h = 1u8;
            if is_pure_tex {'''
PATCHED = '''            let mut h = 1u8;
            // IbWriter bit 3 disallows same-domain CCU reuse for aliased images.
            if (self.root_is_heap || self.aliasable) && matches!(
                tok.kind,
                k if k == ResourceKind::Texture2D as u16
                    || k == ResourceKind::TextureView as u16
                    || k == ResourceKind::ExternalIoSurface as u16
            ) {
                h |= 8u8;
            }
            if is_pure_tex {'''


def patch(nm: Path) -> None:
    source = nm / 'rust/metal-plan/src/resource.rs'
    # Frontend and PM4-only host fixtures intentionally omit the Rust workspace.
    if not source.exists() and not (nm / 'Cargo.toml').exists() and not (nm / 'rust/metal-plan').exists():
        return
    text = source.read_text(encoding='utf-8')
    if text.count(PATCHED) == 1 and ANCHOR not in text:
        return
    if text.count(ANCHOR) != 1 or PATCHED in text:
        raise ValueError('Review NativeMetal ManagedResource::barrier_hints before updating the X1-85 adapter')
    source.write_text(text.replace(ANCHOR, PATCHED), encoding='utf-8')
