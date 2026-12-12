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
struct IOMemoryMap {
    uint32_t slots[1024] = {};
    uintptr_t getVirtualAddress() { ++reads; return reinterpret_cast<uintptr_t>(slots); }
    void release() { abort(); } // The worker must keep the mapping for its lifetime.
};
struct IODeviceMemory {
    static IODeviceMemory *withRange(uint64_t, uint64_t) { return new IODeviceMemory; }
    IOMemoryMap *map(unsigned flags) {
        assert(flags == (kIOMapReadOnly | kIOMapInhibitCache | kIOMapAnywhere));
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
struct OSIterator {
    void *getNextObject() { return nullptr; }
    void release() {}
};
struct OSDictionary { void release() {} };
struct IOService {
    static OSDictionary *serviceMatching(const char *) { return nullptr; }
    static OSIterator *getMatchingServices(OSDictionary *) { return nullptr; }
};
#define OSDynamicCast(type, x) static_cast<type *>(x)
