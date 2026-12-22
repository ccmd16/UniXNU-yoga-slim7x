// SPDX-License-Identifier: BSD-2-Clause-Patent
// PCIe4 only. Firmware owns reset, rails and clocks. Validate the live
// outbound region before any endpoint read, then validate the 83ED identity.
bool enabledRegion(unsigned type,uint64_t pa,uint64_t size) {
    for(unsigned off=0;off<0x800;off+=0x200) {
        if(!(gAtu.r32(off+4)&0x80000000u) || (gAtu.r32(off)&31)!=type) continue;
        const auto base=(uint64_t(gAtu.r32(off+12))<<32)|gAtu.r32(off+8);
        const auto limit=gAtu.r32(off+16);
        const auto dest=(uint64_t(gAtu.r32(off+24))<<32)|gAtu.r32(off+20);
        if(base<=pa && limit>=pa+size-1 &&
           (type==4 ? dest+(pa-base)==0x01000000 : dest==base)) return true;
    }
    return false;
}

bool openedMem=false;
uint32_t originalCommand=0,oldMsi[4]{};
void disarm() {
    if(!__atomic_exchange_n(&owned,false,__ATOMIC_ACQ_REL) || failedAccess()) return;
    gDbi.w32(0x828,0);
    if(!(gDbi.r32(0x80)&(1u<<29)) || gCfg.r32(0)!=0x110717cb) return;
    gCfg.w32(4,originalCommand);
    const auto m=wifiPci.msi_cap;
    const auto ctl=gCfg.r32(m);
    if(ctl&0x10000) gCfg.w32(m,ctl&~0x10000u);
    if((gCfg.r32(4)&4) || failedAccess()) return;
    for(unsigned i=0;i<4;i++) gDbi.w32(0x820+4*i,oldMsi[i]);
    if(openedMem && gAtu.r32(8)==kMemWinBase && gAtu.r32(20)==kMemWinBase) gAtu.w32(4,0);
}
bool hwSetup() {
    Map clocks;
    if(!clocks.open(0x16b000,4096)) return refuse(3);
    const auto power=clocks.r32(4);
    if(power==UINT32_MAX || !(power>>31) || (clocks.r32(0)&1) ||
       ((clocks.r32(0x1c)|clocks.r32(0x28)|clocks.r32(0x34)|clocks.r32(0x38))>>31) ||
       failedAccess()) return refuse(3);
    if(!gDbi.open(kDbiPhys,4096) || !gAtu.open(kAtuPhys,4096) ||
       !gParf.open(0x01c08000,0x2000) || !(gDbi.r32(0x80)&(1u<<29)) ||
       !enabledRegion(4,kCfgPhys,4096) || failedAccess()) return refuse(4);
    if(!gCfg.open(kCfgPhys,4096)) return refuse(5);
    uint32_t snap[64];
    for(unsigned i=0;i<64;i++) snap[i]=gCfg.r32(i*4);
    if(failedAccess() || yoga_wifi_parse_pci(4,0x100,reinterpret_cast<const uint8_t *>(snap),
                                      sizeof(snap),&wifiPci)) return refuse(6);
    originalCommand=snap[1]&65535;
    if((originalCommand&4) || wifiPci.msi_vectors<16 || (snap[wifiPci.msi_cap/4]&0x10000)) return refuse(7);
    const auto bar=((uint64_t(snap[5])<<32)|snap[4])&~15ull;
    if((snap[4]&1) || bar<kMemWinBase || bar>kMemWinLimit+1ull-kBarLen ||
       (bar&(kBarLen-1)) || !gBar.open(bar,kBarLen)) return refuse(8);
    barPhys=bar;
    gCfgLock=IOSimpleLockAlloc();
    uint64_t msi=0;
    if(!gCfgLock || !pDmaAlloc(4096,&msi) || !msi || msi>0xfffff000 || (msi&4095)) return refuse(9);
    if(yoga_halting() || gCfg.r32(0)!=snap[0] || gCfg.r32(16)!=snap[4] ||
       gCfg.r32(20)!=snap[5] || failedAccess()) return refuse(10);
    for(unsigned i=0;i<4;i++) oldMsi[i]=gDbi.r32(0x820+4*i);
    if(failedAccess() || (oldMsi[2]&~oldMsi[3])) return refuse(7);
    // Only program a disabled outbound region. Leave an existing valid mapping alone.
    if(!enabledRegion(0,bar,kBarLen)) {
        if((gAtu.r32(4)>>31) || failedAccess()) return refuse(15);
        gAtu.w32(8,kMemWinBase);gAtu.w32(12,0);gAtu.w32(16,kMemWinLimit);
        gAtu.w32(20,kMemWinBase);gAtu.w32(24,0);gAtu.w32(0,0);
        if(failedAccess()) return refuse(15);
        gAtu.w32(4,1u<<31);
        openedMem=true;
        for(unsigned n=0;n<100 && !(gAtu.r32(4)>>31);n++) IODelay(1);
        if(!enabledRegion(0,bar,kBarLen) || failedAccess()) {
            gAtu.w32(4,0);
            return refuse(15);
        }
    }
    __atomic_store_n(&owned,true,__ATOMIC_RELEASE);
    gMsiAddr=uint32_t(msi);
    gDbi.w32(0x820,gMsiAddr);gDbi.w32(0x824,0);
    gDbi.w32(0x82c,0);gDbi.w32(0x828,UINT32_MAX);gDbi.w32(0x830,UINT32_MAX);
    if(failedAccess() || gDbi.r32(0x820)!=gMsiAddr || gDbi.r32(0x824) ||
       !(gDbi.r32(0x80)&(1u<<29)) || yoga_halting()) return refuse(16);
    gCfg.w32(4,(snap[1]&65535)|6);
    return (!failedAccess() && (gCfg.r32(4)&6)==6) || refuse(16);
}
