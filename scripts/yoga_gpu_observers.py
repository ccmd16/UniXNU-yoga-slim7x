# SPDX-License-Identifier: MIT
"""Numeric display producer observations on the pinned v2 submission ABI."""


def insert(text, anchor, block):
    if text.count(anchor) != 1:
        raise ValueError(f"Review changed Adreno publisher near {anchor}")
    return text.replace(anchor, block + anchor, 1)


def publisher(source):
    if 'NativeAdrenoMethodSubmitManifestFlex' in source:
        raise ValueError("This profile requires the upstream fixed manifest ABI")
    source = insert(source, 'extern "C" unsigned yoga_ui_event(unsigned);', """
// Keep gpu_flow [0:2] reserved for the compact ABI. A zero mask in gpu_ws[2]
// means no compositor sample arrived. Counters are independent observations.
static uint32_t yogaFlow[7], yogaWs[9], yogaDock[4], yogaAB;
extern "C" uint32_t yoga_gpu_ab(void) {
    return __atomic_load_n(&yogaAB,__ATOMIC_RELAXED);
}
extern "C" void yoga_gpu_flow(uint32_t *out) {
    for(unsigned i=0;i<7;++i)out[i]=__atomic_load_n(yogaFlow+i,__ATOMIC_RELAXED);
}
extern "C" void yoga_gpu_ws(uint32_t *out) {
    for(unsigned i=0;i<9;++i)out[i]=__atomic_load_n(yogaWs+i,__ATOMIC_ACQUIRE);
    for(unsigned i=0;i<4;++i)out[i+9]=__atomic_load_n(yogaDock+i,__ATOMIC_RELAXED);
}
""")
    anchor = '    if((type>>16)==NativeAdrenoPluginOpenType && (type&0xffff)) {'
    source = insert(source, anchor, """    // Reserved numeric observations, with no new connection or selector.
    if ((type >> 24) == 0x5au) {
        const unsigned lane = (type >> 21) & 7u;
        if (owningTask != kernel_task && lane < 6) {
            char name[20] = {};
            proc_selfname(name,sizeof name);
            if (isRenderServer(name,sizeof name)) {
                __atomic_store_n(yogaWs+3+lane,type&0x1fffffu,__ATOMIC_RELAXED);
                __atomic_fetch_or(yogaWs+2,1u<<lane,__ATOMIC_RELEASE);
            }
        }
        return kIOReturnUnsupported;
    }
""")
    source = insert(source, '        if (owningTask != kernel_task && value >= 0x5901u', """
        if (owningTask != kernel_task && value >= 0x5921u && value <= 0x593fu) {
            char caller[20] = {};
            proc_selfname(caller,sizeof caller);
            if(isRenderServer(caller,sizeof caller)) {
                if(value>=0x5926u) __atomic_fetch_or(yogaWs+2,1u<<(6u+value-0x5926u),__ATOMIC_RELAXED);
                else __atomic_store_n(yogaFlow+2+(value-0x5921u),1u,__ATOMIC_RELAXED);
            }
            return kIOReturnUnsupported;
        }
        // 26..28 = pending WS restart, 29..31 = last request noticed
        // by the previous or current WS timer, even after a timeout.
        if (owningTask != kernel_task && value >= 0x5960u && value <= 0x5968u) {
            char name[32] = {};
            proc_selfname(name,sizeof name);
            if (isRenderServer(name,sizeof name)) {
                const unsigned mode = value - 0x5960u;
                uint32_t prior = __atomic_load_n(&yogaAB, __ATOMIC_RELAXED);
                uint32_t next;
                do {
                    // A fresh WS drops the old WS profile only. Keep the
                    // live layout, ordinary app and last request evidence.
                    next = mode == 8 ? (prior & 0xe000ffffu) :
                        mode == 0 ? (prior & ~(7u << 26)) :
                        ((prior & 0x03ffffffu) | (mode << 26) | (mode << 29));
                } while (!__atomic_compare_exchange_n(&yogaAB, &prior, next, false,
                                                      __ATOMIC_RELAXED, __ATOMIC_RELAXED));
            }
            return kIOReturnUnsupported;
        }
        // Sticky experiment evidence only. No layout or command changes here.
        if (owningTask != kernel_task && value >= 0x5950u && value <= 0x595fu) {
            char name[32] = {};
            proc_selfname(name,sizeof name);
            const unsigned bit = value - 0x5950u;
            const bool app = !strcmp(name,"System Settings") || !strcmp(name,"TextEdit") ||
                !strcmp(name,"Calculator") || !strncmp(name,"KeyboardSetupAs",15);
            // Preserve 0..5 live layout and 6..15 app results. A new
            // WindowServer publishes its own startup results in 16..25.
            const bool ws = isRenderServer(name,sizeof name);
            if (ws || (bit >= 6 && app)) {
                const unsigned index = ws && bit >= 6 ? bit + 10 : bit;
                __atomic_fetch_or(&yogaAB,1u<<index,__ATOMIC_RELAXED);
            }
            return kIOReturnUnsupported;
        }
""")
    source = insert(source, '            __atomic_fetch_or(&yogaPluginMilestones, bit, __ATOMIC_RELAXED);', """            if (!strncmp(caller,"Dock",sizeof caller) && value<=0x5904u)
                __atomic_fetch_or(yogaDock,bit,__ATOMIC_RELAXED);
""")
    return insert(source, '            yogaLastSubmitStatus = uint32_t(status);', """            if (method == NativeAdrenoMethodSubmitManifest)
                __atomic_fetch_add(yogaWs+(status ? 1 : 0),1u,__ATOMIC_RELAXED);
            if (!strncmp(connection->name_,"Dock",sizeof connection->name_)) {
                __atomic_fetch_add(yogaDock+(status ? 2 : 1),1u,__ATOMIC_RELAXED);
                if (status) __atomic_store_n(yogaDock+3,uint32_t(status),__ATOMIC_RELAXED);
            }
""")
