// SPDX-License-Identifier: MIT
// Syntax-check the actual staged blocks with ARC and lightweight mocks on a
// host without Apple frameworks. The Darwin job checks the real SDK types.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>
using BOOL = bool;
constexpr bool YES = true, NO = false;
#define nil ((id)0)
#define NMV2_LOCK(...) if (true)
static bool nm_v2_query_vm_object_identity(uint64_t,uint64_t,uint64_t*,uint64_t*) { return false; }
#include "flow.inc"
enum { NM_ADRENO_X185_CHIP_ID = 0x43050c01, NM_V2_OK=0, NM_V2_ERR_BACKEND=-2, NM_V2_ERR_TIMEOUT=-3 };
using dispatch_block_t = void (^)(void);
using dispatch_queue_t = id;
using dispatch_group_t = id;
using dispatch_semaphore_t = id;
id dispatch_semaphore_create(long);
long dispatch_semaphore_wait(id, uint64_t);
long dispatch_semaphore_signal(id);
constexpr uint64_t DISPATCH_TIME_FOREVER = UINT64_MAX;
const char *getprogname();
using dispatch_queue_attr_t = id;
enum { DISPATCH_TIME_NOW=0, QOS_CLASS_USER_INTERACTIVE=1 };
int dispatch_group_wait(id,uint64_t);
uint64_t dispatch_time(uint64_t,int64_t);
void dispatch_group_async(id,id,dispatch_block_t);
id dispatch_group_create();
#define DISPATCH_QUEUE_SERIAL nil
id dispatch_queue_attr_make_with_qos_class(id,int,int);
id dispatch_queue_create(const char *,id);
int32_t nm_v2_wait_fence(void *, uint64_t, uint64_t);
uint64_t nm_v2_fence_wait_timeout_ns();
bool nm_v2_is_window_server_proc();
void nm_v2_oslog_err(const char *, int);
void yoga_ws_once(unsigned,unsigned);
void yoga_ws_flow(unsigned,unsigned,uint32_t);
enum { KERN_SUCCESS=0 };
int IOObjectRetain(unsigned);
int IOObjectRelease(unsigned);
void dispatch_async(id,dispatch_block_t);
enum { MTLCommandBufferStatusError=5 };
thread_local const void *tNMV2ActiveSubmitQueue, *tNMV2ActiveCallbackQueue;
size_t IOSurfaceGetAllocSize(void *);
@interface NSObject
+ (Class)class;
- (BOOL)isKindOfClass:(Class)cls;
@end
@interface NSArray<__covariant T>: NSObject
@property(readonly) unsigned count;
- (unsigned long)countByEnumeratingWithState:(void *)p objects:(__unsafe_unretained id *)items count:(unsigned long)n;
@end
@interface NSError: NSObject
@property(readonly) int code;
@end
NSError *nm_make_error(int,id);
@interface NMV2SharedEvent: NSObject @end
@interface NMV2PendingEventOp: NSObject {@public id _event;} @end
@interface NMV2IoSurfaceShadowRoot: NSObject {
@public NMV2PhysRange _physRange;
    void *_iosurface;
} @end
@interface NMV2ShadowSyncEntry: NSObject {
@public NMV2IoSurfaceShadowRoot *_root;
} @end
@interface NMV2DeviceState: NSObject {
@public void *_dev;
    struct { unsigned chip_id; } _devInfo;
    unsigned _acceleratorPort;
    dispatch_queue_t _completionQueue;
}
- (void)_dispatchCompletion:(dispatch_block_t)b;
- (void)_retireOrDeferDirectLease:(uint64_t)lease waitCode:(int)code fenceRetired:(BOOL)retired fence:(uint64_t)fence;
- (BOOL)_finalizeShadowEntriesAfterRetire:(id)entries commitOk:(BOOL)ok fenceRetired:(BOOL)retired outError:(NSError **)err;
- (void)_finishCommittedShadowWrites:(id)roots committedDirectWriteId:(uint64_t)i;
@end
@interface Queue: NSObject {
@public dispatch_queue_t _nmRetireLane, _nmDeliveryLane, _callbackQueue;
    dispatch_group_t _nmDispatched;
}
- (id)completionQueue;
- (BOOL)_isOnSubmitQueue;
@end
@interface Condition: NSObject
- (void)lock;
- (void)unlock;
- (void)wait;
@end
@interface NMV2CommandBuffer: NSObject {
    Queue *_queue;
    NMV2DeviceState *_deviceState;
    uint64_t _fenceValue,_committedDirectWriteId;
    NSArray<NMV2IoSurfaceShadowRoot *> *_committedShadowWriteRoots;
    std::shared_ptr<nm_surface::Observation> _nmNotification;
    BOOL _hasTailSignalsAtCommit, _hasGpuCommands, _hasEventWaits, _yogaDirectAtCommit;
    NSArray<NMV2PendingEventOp *> *_pendingEventSignals;
    NSArray *_scheduledHandlers;
    NSError *_error;
    std::atomic<uint8_t> _directWaitState;
    BOOL _hasShadowAtCommit, _waitFlagAtCommit, _hasSegmentsAtCommit;
    BOOL _finished, _submitDone;
    std::atomic<bool> _submitDoneAtomic;
    int _status, _waitCondWaiters;
    Condition *_waitCond;
}
@end
@interface NMV2CommandBuffer (Completion)
- (void)waitUntilScheduled;
- (void)_completeWithWaitCode:(int)code fenceRetired:(BOOL)retired deviceState:(id)st
    tailShadowSyncs:(id)sync tailReservationsHeld:(BOOL)held tailCommitOk:(BOOL)ok tailDirectLeaseId:(uint64_t)lease;
@end
@implementation NMV2CommandBuffer
- (void)checkOrdinary:(BOOL)isWs {
    BOOL hasCapWrite=NO,hasPresentAtCommit=NO;
#include "submit_only.inc"
}
- (void)check {
    NSArray<NMV2CommandBuffer *> *coalescedFollowers=nil;
    NSArray<NMV2ShadowSyncEntry *> *mergedTailShadowSyncs=nil,*tailExplicitShadowSyncs=nil;
    NSArray *segs=nil,*tailDeferredUboCopies=nil,*waits=nil;
    struct Direct { NMV2PhysRange range; };
    std::vector<Direct> tailDirectAccesses;
    BOOL allSubmittedFencesRetired=true, needSyncRetire=false, tailReservationsHeld=true, tailCommitOk=true;
    BOOL hasExistingError=false, hasAnyPresent=false, hasShadowedPresent=false, hasDirectCaptureWrite=false;
    NMV2DeviceState *st=_deviceState;
    int32_t commitRc=0;
    uint64_t submittedFence=1,tailDirectLeaseId=0;
    const uint64_t deadline=nm_v2_fence_wait_timeout_ns();
    auto remainingWaitNs=[deadline]{return deadline;};
    dispatch_queue_t cbQ=nil;
    const BOOL armedDirectWait=false;
#include "guard.inc"
#include "register.inc"
#include "arm.inc"
    dispatch_block_t scheduled=^{
#include "notify.inc"
    };
    scheduled();
#include "retire.inc"
#include "direct.inc"
}
@end
