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
enum class ProbeMode { Off, MapFailure, ReadFailure, FifoDisabled, Ready, Packing, Active, GuardFault };
static ProbeMode probeMode;
static unsigned probeMaps, probeReads, probeReleases;
struct IOMemoryMap {
    bool temporary = false;
    uint32_t slots[1024] = {};
    uintptr_t getVirtualAddress() { if (!temporary) ++reads; return reinterpret_cast<uintptr_t>(slots); }
    void release() {
        assert(temporary); // The worker must keep its other mappings for its lifetime.
        ++probeReleases;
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
        if (address == 0x00b80000) {
            assert(probeMode != ProbeMode::Off);
            ++probeMaps;
            if (probeMode == ProbeMode::MapFailure) return nullptr;
            auto *probe = new IOMemoryMap;
            probe->temporary = true;
            probe->slots[0x68 / 4] = 0x302;
            probe->slots[0x48 / 4] = 77;
            probe->slots[0x64 / 4] = probeMode == ProbeMode::FifoDisabled ? 5 : 0;
            probe->slots[0x260 / 4] = 0x7f8fe;
            probe->slots[0x264 / 4] = 0xffefe;
            probe->slots[0x284 / 4] = 0x7f8fe;
            probe->slots[0x288 / 4] = probeMode == ProbeMode::Packing ? 0xbb : 0xffefe;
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
inline void IOLockLock(IOLock *) { ++queued; }
inline void IOLockUnlock(IOLock *) {}
inline bool IOLockTryLock(IOLock *) { ++tries; return !deny; }
inline void IODelay(unsigned us) {
    assert(us == 50);
    if (++pauses == unlockAt) unlockDMA();
}

enum { gIODTPlane = 0 };
struct OSData {
    unsigned getLength() { return 0; }
    void *getBytesNoCopy() { return nullptr; }
};
struct IORegistryEntry {
    static IORegistryEntry *fromPath(const char *, int) { return nullptr; }
    OSData *getProperty(const char *) { return nullptr; }
    void release() {}
};
static bool censusEnabled;
static unsigned censusQueries;
struct OSIterator {
    int remaining;
    void *getNextObject() { return remaining-- > 0 ? this : nullptr; }
    void release() { delete this; }
};
struct OSDictionary { int count; void release() { delete this; } };
struct IOService {
    static OSDictionary *serviceMatching(const char *name) {
        if (!censusEnabled) return nullptr;
        if (!strcmp(name, "AppleUSBXHCI")) { ++censusQueries; return new OSDictionary{1}; }
        if (!strcmp(name, "IOUSBHostDevice")) { ++censusQueries; return new OSDictionary{3}; }
        if (!strcmp(name, "IOUSBHostHIDDevice")) { ++censusQueries; return new OSDictionary{0}; }
        if (!strcmp(name, "IOHIDDevice")) { ++censusQueries; return new OSDictionary{-1}; }
        return nullptr;
    }
    static OSIterator *getMatchingServices(OSDictionary *d) {
        return d->count < 0 ? nullptr : new OSIterator{d->count};
    }
};
#define OSDynamicCast(type, x) static_cast<type *>(x)
