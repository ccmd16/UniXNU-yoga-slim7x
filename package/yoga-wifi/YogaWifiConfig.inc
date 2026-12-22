// SPDX-License-Identifier: BSD-2-Clause-Patent
int pFwGet(const char *path,const uint8_t **data,size_t *size) {
    if(!path || !data || !size) return -22;
    const char *base=path;
    for(const char *s=path;*s;s++) if(*s=='/') base=s+1;
    if(strcmp(base,"amss.bin") && strcmp(base,"m3.bin") && strcmp(base,"board-2.bin")) return -2;
    *data=yoga_wireless_blob(base,size);
    return *data ? 0 : -2;
}

yoga_wifi_pci wifiPci{};
uint32_t gMsiAddr=0;
uint64_t gMsiSeen=0,barPhys=0;
int bMsiTarget(uint32_t *lo,uint32_t *hi,uint32_t *data) {
    if(!online() || !gMsiAddr || !lo || !hi || !data) return -1;
    *lo=gMsiAddr;*hi=0;*data=0;
    return 0;
}
// No physical mapping callback outside the already-owned BAR0.
void *bMapPhys(uint64_t pa,size_t n) {
    if(!online() || !gBar.va || !n || n>kBarLen || pa-barPhys>kBarLen-n) return nullptr;
    return const_cast<uint8_t *>(gBar.va)+(pa-barPhys);
}
int bCfgRead(int off,int size,uint32_t *v) {
    uint16_t o=0;
    if(!online() || !v || yoga_wifi_cfg_offset(&wifiPci,off,size,&o)) return -22;
    IOSimpleLockLock(gCfgLock);
    const auto dword=gCfg.r32(o&~3u);
    IOSimpleLockUnlock(gCfgLock);
    *v=(dword>>((o&3)*8)) & (size==4?UINT32_MAX:((1u<<(size*8))-1u));
    return __atomic_load_n(&mapError,__ATOMIC_ACQUIRE)?-5:0;
}
int bCfgWrite(int off,int size,uint32_t value) {
    uint16_t o=0;
    if(!online() || yoga_wifi_cfg_offset(&wifiPci,off,size,&o)) return -22;
    const unsigned m=wifiPci.msi_cap,pcie=wifiPci.pcie_cap;
    // MSI address must target the one reserved DWC doorbell. Device and
    // Link Control share DWORDs with W1C Status, so always zero the latter.
    const bool control=(o==pcie+8 || o==pcie+16) && size==2;
    const bool msi=size==4 && (o==m || (o==m+4 && value==gMsiAddr) ||
        (o==m+8 && !value) || (o==m+12 && wifiPci.msi_64 && !value));
    if(!control && !msi) return -22;
    if(o==m && (1u<<((value>>20)&7u))>wifiPci.msi_vectors) return -22;
    IOSimpleLockLock(gCfgLock);
    gCfg.w32(o,control ? value&65535u : value);
    IOSimpleLockUnlock(gCfgLock);
    return __atomic_load_n(&mapError,__ATOMIC_ACQUIRE)?-5:0;
}
