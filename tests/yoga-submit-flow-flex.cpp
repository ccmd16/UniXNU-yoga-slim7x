// SPDX-License-Identifier: MIT
// Included in the real Adreno740 OBS-3 host fixture after its legacy tests.
{
    Path path;
    initPath(path, 0);
    NativeAdrenoAbiParams params{};
    CHECK(path.client.query(&params)==kIOReturnSuccess);
    CHECK((params.flags & NativeAdrenoParamsSubmitManifestFlex) && !(params.flags & (3u<<10)));
    NativeAdrenoAbiBoAlloc alloc{4096,12,0};
    NativeAdrenoAbiBoAllocReply ib{};
    CHECK(path.client.allocBo(&alloc,&ib)==kIOReturnSuccess);
    NativeAdrenoAbiBoMap map{ib.handle,0x800000,3,0,2,0};
    NativeAdrenoAbiBoMapReply mapped{};
    CHECK(path.client.mapBo(&map,&mapped)==kIOReturnSuccess);
    const uint64_t imported=importWritable(path,0x11000000,8192,0x810000);
    using H=NativeAdrenoAbiSubmitManifestFlexHdr;
    using A=NativeAdrenoAbiSubmitAccess;
    const NativeAdrenoAbiSubmitBuffer buf{ib.handle,0x800000,256};
    const A rw{imported,0,2|NativeAdrenoAccessFlagRead|NativeAdrenoAccessFlagWrite,0};
    const H good{1,160,7,0,0,0,0,42};
    std::vector<uint8_t> wire(1+sizeof(H)+168*sizeof(A),0);
    // Deliberately unaligned input to detect record casts.
    uint8_t *p=wire.data()+1;
    NativeAdrenoAbiSubmitReply reply{};
    auto submit=[&](H h,size_t bytes,size_t out=sizeof(NativeAdrenoAbiSubmitReply)) {
        std::memcpy(p,&h,sizeof(h));
        return path.client.dispatch(21,p,bytes,&reply,out,&ringclock);
    };
    const size_t bytes=sizeof(good)+161*sizeof(A);
    std::memcpy(p+sizeof(H),&buf,sizeof(buf));
    uint8_t *access=p+sizeof(H)+sizeof(buf);
    for(unsigned i=0;i<160;++i)std::memcpy(access+i*sizeof(A),&rw,sizeof(A));
    for(size_t n=0;n<bytes;++n)CHECK(submit(good,n)==kIOReturnBadArgument);
    CHECK(submit(good,bytes+1)==kIOReturnBadArgument);
    CHECK(submit(good,bytes,0)==kIOReturnBadArgument);
    for(auto bad : {0u,2u,33u,UINT32_MAX}){
        H h=good;
        h.buffer_count=bad;
        CHECK(submit(h,bytes)==kIOReturnBadArgument);
    }
    H h=good;
    h.access_count=161;
    CHECK(submit(h,bytes+sizeof(A))==kIOReturnBadArgument);
    h=good;h.reserved=1;
    CHECK(submit(h,bytes)==kIOReturnBadArgument);
    h=good;h.manifest_flags=3;
    CHECK(submit(h,bytes)==kIOReturnBadArgument);
    h=good;h.manifest_flags=7|0x80000000;
    CHECK(submit(h,bytes)==kIOReturnBadArgument);
    h=good;h.queue=UINT64_MAX;
    CHECK(submit(h,bytes)==kIOReturnBadArgument);
    for(auto bad : {A{0,0,rw.pages_and_flags,0}, A{imported,UINT32_MAX,rw.pages_and_flags,0},
                    A{imported,0,0,0},A{imported,0,1,0}}){
        std::memcpy(access+159*sizeof(A),&bad,sizeof(A));
        CHECK(submit(good,bytes)==kIOReturnBadArgument);
    }
    std::memcpy(access+159*sizeof(A),&rw,sizeof(A));
    CHECK(path.client.dispatch(22,p,bytes,&reply,sizeof(reply),&ringclock)==kIOReturnUnsupported);
    CHECK(path.execbuf.outstanding()==0);
    resetObs3Stats();
    CHECK(submit(good,bytes)==kIOReturnSuccess && reply.fence==1);
    CHECK(native_adreno_obs3_stats[0][19]==160 && native_adreno_obs3_stats[0][2]==1);
    fencemem[1]=1;
    CHECK(path.execbuf.retireCompleted()==kIOReturnSuccess);
    h=good;h.buffer_count=8;h.manifest_flags=5|(1u<<12);
    for(unsigned i=0;i<8;++i)std::memcpy(p+sizeof(H)+i*sizeof(buf),&buf,sizeof(buf));
    for(unsigned i=0;i<160;++i)std::memcpy(p+sizeof(H)+8*sizeof(buf)+i*sizeof(A),&rw,sizeof(A));
    resetObs3Stats();
    CHECK(submit(h,4080)==kIOReturnSuccess && reply.fence==2);
    CHECK(native_adreno_obs3_stats[0][2]==0 && native_adreno_obs3_stats[0][8]==1);
    fencemem[1]=2;
    CHECK(path.execbuf.retireCompleted()==kIOReturnSuccess);
    for(uint64_t handle : {ib.handle,imported}){
        NativeAdrenoAbiBoFree fr{handle};
        CHECK(path.client.freeBo(&fr)==kIOReturnSuccess);
    }
    CHECK(path.client.close()==kIOReturnSuccess);
    std::puts("PASS compact 21 negotiation, truncation, ownership, 160 accesses, 4080 B fallback and 22 disabled");
}
