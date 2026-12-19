// SPDX-License-Identifier: MIT
#pragma once
#include <cstdio>
#include <cstdint>
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <cstddef>
using IOReturn = int;
using thread_t = void *;
using wait_result_t = int;
constexpr int KERN_SUCCESS = 0;
void IOSleep(unsigned);
int kernel_thread_start(void (*)(void *, int), void *, void **);
void thread_deallocate(void *);
bool PE_parse_boot_argn(const char *, void *, unsigned);
bool PE_parse_boot_arg_str(const char *, char *, unsigned);
inline void *IOMalloc(size_t n) { return malloc(n); }
inline void *IOMallocZero(size_t n) { return calloc(1, n); }
inline void IOFree(void *p, size_t) { free(p); }
static unsigned maps, reads, pauses, unlockAt, queued, tries;
static bool deny;
void unlockDMA();

using IOPhysicalAddress = uint64_t;
using IOByteCount = uint64_t;
using IOOptionBits = uint32_t;
using IOLock = int;
enum {
    kIOMapReadOnly = 1, kIOMapInhibitCache = 2, kIOMapAnywhere = 4,
    kIODirectionInOut = 8, kIOMemoryPhysicallyContiguous = 16,
    kIOMemoryMapperNone = 64, kernel_task = 0, kIOReturnSuccess = 0,
    kIOReturnBadArgument = -1, kIOReturnBusy = -2, kIOReturnIOError = -3
};
enum class ProbeMode { Off, MapFailure, ReadFailure, FifoDisabled, Ready, Packing, Active, GuardFault, ClockUnsafe,
                       LabReady, LabIrq, LabScl, LabLines, LabFault, LabOnly, LabPacking };
static ProbeMode probeMode;
static unsigned probeMaps, probeReads, probeReleases, gateReads, gateReleases;
struct IOMemoryMap {
    bool temporary = false, gate = false;
    uint32_t slots[1024] = {};
    uintptr_t getVirtualAddress() { if (!temporary) ++reads; return reinterpret_cast<uintptr_t>(slots); }
    void release() {
        assert(temporary); // The worker must keep its other mappings for its lifetime.
        if (gate) ++gateReleases;
        else ++probeReleases;
        delete this;
    }
};
struct IODeviceMemory {
    uint64_t address;
    static IODeviceMemory *withRange(uint64_t address, uint64_t length) {
        assert(length == 4096);
        return new IODeviceMemory{address};
    }
    IOMemoryMap *map(unsigned flags) {
        assert(flags == (kIOMapReadOnly | kIOMapInhibitCache | kIOMapAnywhere));
        if (address == 0x00152000 || address == 0x00123000 || address == 0x00142000) {
            auto *gate = new IOMemoryMap;
            gate->temporary = gate->gate = true;
            if (address == 0x00152000 && probeMode != ProbeMode::ClockUnsafe)
                gate->slots[0x20 / 4] = (1u<<6) | (1u<<7) | (1u<<10);
            return gate;
        }
        if (address == 0x00b80000) {
            assert(probeMode != ProbeMode::Off);
            ++probeMaps;
            if (probeMode == ProbeMode::MapFailure) return nullptr;
            auto *probe = new IOMemoryMap;
            probe->temporary = true;
            probe->slots[0x68 / 4] = probeMode >= ProbeMode::LabReady ? 0x303 : 0x302;
            probe->slots[0x48 / 4] = probeMode >= ProbeMode::LabReady ? 0x21 : 77;
            probe->slots[0x614 / 4] = probeMode == ProbeMode::LabIrq ? 8 : 0;
            probe->slots[0x278 / 4] = probeMode == ProbeMode::LabScl ? 0 : 0x503018;
            probe->slots[0x908 / 4] = probeMode == ProbeMode::LabLines ? 1 : 3;
            probe->slots[0x64 / 4] = probeMode == ProbeMode::FifoDisabled ? 5 : 0;
            probe->slots[0x260 / 4] = 0x7f8fe;
            probe->slots[0x264 / 4] = 0xffefe;
            probe->slots[0x284 / 4] = 0x7f8fe;
            probe->slots[0x288 / 4] = (probeMode == ProbeMode::Packing || probeMode == ProbeMode::LabPacking) ? 0xbb : 0xffefe;
            probe->slots[0xe24 / 4] = (32u << 24) | (16u << 16);
            probe->slots[0xe28 / 4] = (32u << 24) | (16u << 16);
            probe->slots[0x040 / 4] = probeMode == ProbeMode::Active ? 1 : 0;
            return probe;
        }
        ++maps;
        auto m = new IOMemoryMap;
        m->slots[0xa4 / 4] = 0x200000 | 631;
        m->slots[0x118 / 4] = 187;
        return m;
    }
    void release() { delete this; }
};
struct IOBufferMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(int, int, uint64_t, int) { return nullptr; }
    int prepare() { return 1; }
    uint64_t getPhysicalSegment(int, IOByteCount *, int) { return 0; }
    void *getBytesNoCopy() { return nullptr; }
};
inline IOLock *IOLockAlloc() { return nullptr; }
static bool ioLocked;
inline void IOLockLock(IOLock *) { assert(!ioLocked); ioLocked = true; ++queued; }
inline void IOLockUnlock(IOLock *) { assert(ioLocked); ioLocked = false; }
inline bool IOLockTryLock(IOLock *) {
    ++tries;
    if (deny || ioLocked) return false;
    ioLocked = true;
    return true;
}
inline void IODelay(unsigned us) {
    assert(us == 50);
    if (++pauses == unlockAt) unlockDMA();
}

static const int gIODTPlane = 0, mockServicePlane = 1;
static const int *gIOServicePlane = &mockServicePlane;
static constexpr unsigned kIORegistryIterateRecursively = 1;
struct OSData {
    unsigned getLength() { return 0; }
    void *getBytesNoCopy() { return nullptr; }
};
struct OSString {
    const char *s;
    const char *getCStringNoCopy() {return s;}
    unsigned getLength() {return unsigned(strlen(s));}
    void release() {}
};
static OSString yes{"true"},no{"false"},blank{""},unitName{"disk9"};
static auto *kOSBooleanTrue=&yes,*kOSBooleanFalse=&no;
struct IORegistryEntry {
    OSString *copyProperty(const char *k) {
        if(!strcmp(k,"BSD Name")) return &unitName;
        if(!strcmp(k,"Whole")) return flags&1?&yes:&no;
        if(!strcmp(k,"Writable")) return &yes;
        return &blank;
    }
    unsigned flags = 0;
    static IORegistryEntry *fromPath(const char *, int) { return nullptr; }
    OSData *getProperty(const char *) { return nullptr; }
    void *metaCast(const char *name) {
        const char *known[] = {"AppleUSBXHCI", "IOUSBHostDevice", "AppleUSBHub", "IOUSBHostHIDDevice", "IOHIDDevice"};
        for (unsigned n=0; n<5; ++n) {
            if (!strcmp(name, known[n])) return flags & (1u << n) ? this : nullptr;
        }
        return nullptr;
    }
    void release() {}
};
static bool censusEnabled;
static unsigned censusQueries, censusResets;
enum class Registry { Normal, Empty, AlwaysInvalid, Retry, NoAllocator, Oversized };
static Registry registry;
struct IORegistryIterator {
    unsigned index = 0;
    bool fresh = true;
    IORegistryEntry entry;
    static IORegistryIterator *iterateOver(const int *p, unsigned flags) {
        assert(p == &mockServicePlane && flags == kIORegistryIterateRecursively && censusEnabled);
        ++censusQueries;
        return registry == Registry::NoAllocator ? nullptr : new IORegistryIterator;
    }
    IORegistryEntry *getNextObject() {
        const unsigned nodes[] = {1, 6, 2, 2, 24, 16, 0};
        if (registry == Registry::Empty) return nullptr;
        if (registry == Registry::Oversized) { entry.flags=0; return &entry; }
        if (index >= sizeof(nodes) / sizeof(nodes[0])) return nullptr;
        entry.flags = nodes[index++];
        return &entry;
    }
    bool isValid() {
        return registry != Registry::AlwaysInvalid && (registry != Registry::Retry || !fresh || index == 0);
    }
    void reset() { index = 0; fresh = false; ++censusResets; }
    void release() { delete this; }
};
struct OSIterator {
    void *getNextObject() { return nullptr; }
    void release() { delete this; }
};
struct OSDictionary { void release() { delete this; } };
struct IOService {
    static OSDictionary *serviceMatching(const char *) { return nullptr; }
    static OSIterator *getMatchingServices(OSDictionary *) { return nullptr; }
};
#define OSDynamicCast(type, x) static_cast<type *>(x)
