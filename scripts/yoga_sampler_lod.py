# SPDX-License-Identifier: MIT
"""Preserve sampler LOD arguments in NativeMetal 7b8620cb parallel render replay."""
from pathlib import Path


SOURCE = Path("objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm")
DEFERRED = "@implementation NMV2DeferredRenderCommandEncoder\n"
OBSERVER = """// Count only overrides that changed the actual packed sampler at replay.
static bool yogaDeferredLodSeen = false;
static bool yoga_deferred_lod_seen(void) {
    return __atomic_load_n(&yogaDeferredLodSeen, __ATOMIC_RELAXED);
}
static void yoga_note_deferred_lod(id<MTLSamplerState> original, NMV2SamplerState *bound) {
    if (!bound || !original || original == bound || yoga_deferred_lod_seen()) return;
    NMV2SamplerState *source = nm_v2_as_sampler(original);
    if (source && memcmp(source->_a740Descriptor, bound->_a740Descriptor, sizeof(bound->_a740Descriptor)))
        __atomic_store_n(&yogaDeferredLodSeen, true, __ATOMIC_RELAXED);
}

"""


def replacements():
    for stage in ("Vertex", "Fragment"):
        setter = f"set{stage}SamplerState"
        for bias in (False, True):
            extra = " lodBias:(float)lodBias" if bias else ""
            signature = (f"- (void){setter}:(id<MTLSamplerState>)sampler lodMinClamp:(float)lodMinClamp "
                         f"lodMaxClamp:(float)lodMaxClamp{extra} atIndex:(NSUInteger)index {{\n")
            discard = " (void)lodBias;" if bias else ""
            old = (f"    (void)lodMinClamp; (void)lodMaxClamp;{discard}\n"
                   f"    [self {setter}:sampler atIndex:index];")
            forward = " lodBias:lodBias" if bias else ""
            # _push copies the block. ARC retains the sampler, and the
            # scalar arguments remain valid after the caller returns.
            new = f"""    if (index >= kNMV2MaxSamplerSlots) return;
    [self _push:^(NMV2RenderCommandEncoder *e) {{
        [e {setter}:sampler lodMinClamp:lodMinClamp lodMaxClamp:lodMaxClamp{forward} atIndex:index];
        if (e && !e->_ended && e->_slots)
            yoga_note_deferred_lod(sampler, e->_slots->{stage.lower()}Samplers[index]);
    }}];"""
            yield signature + old + "\n}", signature + new + "\n}"

        old = ("    (void)lodMinClamps; (void)lodMaxClamps;\n"
               f"    [self {setter}s:samplers withRange:range];")
        # Read only the slots the ordinary encoder can accept. Capture
        # one binding at a time rather than closing over caller arrays.
        new = f"""    if (_ended || !lodMinClamps || !lodMaxClamps || range.location >= kNMV2MaxSamplerSlots) return;
    const NSUInteger remaining = kNMV2MaxSamplerSlots - range.location;
    for (NSUInteger i = 0; i < range.length && i < remaining; ++i) {{
        [self {setter}:(samplers ? samplers[i] : nil)
            lodMinClamp:lodMinClamps[i] lodMaxClamp:lodMaxClamps[i] atIndex:(range.location + i)];
    }}"""
        yield old, new


def patch(nm: Path) -> None:
    path = nm / SOURCE
    text = path.read_text(encoding="utf-8")
    if text.count(DEFERRED) != 1:
        raise ValueError("Expected one NativeMetal deferred render encoder")
    start = text.index(DEFERRED)
    end = text.index("\n@end", start)
    body = text[start:end]
    pairs = list(replacements())
    if (text.count(OBSERVER) == 1 and
            all(body.count(new) == 1 and old not in body for old, new in pairs)):
        return
    if "static bool yogaDeferredLodSeen" in text:
        raise ValueError("Partial deferred sampler observer")
    for old, new in pairs:
        if body.count(old) != 1 or new in body:
            raise ValueError("Review changed or partially patched deferred sampler bindings")
        body = body.replace(old, new)
    path.write_text(text[:start] + OBSERVER + body + text[end:], encoding="utf-8")
