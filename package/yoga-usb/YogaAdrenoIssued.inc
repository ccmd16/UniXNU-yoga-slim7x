// SPDX-License-Identifier: MIT
// NativeAdrenoSubmit numbers work globally in preempt mode only. With a
// single ring, that ring owns the counter, including jobs before publication.
// Comparing its high half against an unused zero via int32_t would lose it.
static inline uint32_t yogaAdrenoIssued(const NativeAdrenoRing *const *rings,
                                        unsigned count, uint32_t issued) {
    if (count==1) return rings[0]->lastSubmitted();
    for (unsigned i=0; i<count; ++i) {
        const uint32_t last=rings[i]->lastSubmitted();
        if (last && (!issued || int32_t(last-issued)>0)) issued=last;
    }
    return issued;
}
