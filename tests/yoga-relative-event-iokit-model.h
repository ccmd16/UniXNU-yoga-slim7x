/* SPDX-License-Identifier: MIT */
#pragma once
#include <assert.h>
#include <stdint.h>
using UInt32=uint32_t;
using SInt32=int32_t;
using IOOptionBits=uint32_t;
using IOReturn=int;
enum { kIOReturnSuccess=0,kIOReturnUnsupported=1,kIOReturnBadArgument=2,kIOReturnNotReady=3 };
constexpr unsigned kIOServiceSynchronous=1,kIOServiceRegisteredState=2;
static constexpr const char *kIOHIDBuiltInKey="Built-In";
inline bool kOSBooleanTrue=true;
inline bool kOSBooleanFalse=false;
class IOService;
struct ModelEvent {unsigned kind;uint64_t time;int x,y;unsigned buttons;};
struct Model {
    unsigned attach=0, starts=0, stops=0, reg=0, n=0;
    uint64_t clock=0;
    bool allowStart=true, delayed=true, suppress=false;
    bool initialLED=false, capsFeedback=false, inHidCallback=false;
    unsigned modifiers=0;
    unsigned scrollResolution=0;
    bool denyModifiers=false;
    bool builtIn=false, rejectIdentity=false;
    const char *transport=nullptr,*productName=nullptr;
    unsigned vid=0,pid=0,version=0;
    IOService *deferredStop=nullptr;
    unsigned forwarded=0;
    bool *revokeOnStart=nullptr;
    ModelEvent events[16]{};
};
extern Model model;
inline uint64_t mach_absolute_time() {return ++model.clock;}
struct OSString {
    const char *value=nullptr;
    void release() {}
    static OSString *withCString(const char *v) {static OSString s;s.value=v;return &s;}
};
struct OSDictionary {
    static OSDictionary *withCapacity(unsigned n) {assert(n==1 || n==2);return new OSDictionary;}
    bool setObject(const char *,OSString *s) {return s!=nullptr;}
    bool setObject(const char *key,bool value) {
        assert(!__builtin_strcmp(key,kIOHIDBuiltInKey));
        model.builtIn=value;
        return !model.rejectIdentity;
    }
    void release() {delete this;}
};
class IOWorkLoop {
public:
    unsigned refs=1;
    void retain() {++refs;}
    void release() {assert(refs);--refs;}
};
class IOService {
    IOService *provider=nullptr;
    unsigned refs=1;
    unsigned state=0;
    bool inactive=false,pending=false;
public:
    IOWorkLoop *loop=nullptr;
    virtual ~IOService()=default;
    virtual IOWorkLoop *getWorkLoop() const {assert(!model.inHidCallback);return loop;}
    virtual bool start(IOService *) {return true;}
    virtual void stop(IOService *) {}
    bool attach(IOService *p) {assert(p && !provider);provider=p;++model.attach;return true;}
    void detach(IOService *p) {assert(provider==p);provider=nullptr;--model.attach;}
    bool isInactive() const {return __atomic_load_n(&inactive,__ATOMIC_ACQUIRE);}
    void removeProvider() {__atomic_store_n(&inactive,true,__ATOMIC_RELEASE);}
    bool terminate(unsigned policy) {
        assert(provider && !isInactive()); removeProvider();
        if(!policy) {
            assert(!model.deferredStop);
            retain();model.deferredStop=this;return true;
        }
        assert(policy==kIOServiceSynchronous);
        stop(provider);detach(provider);return true;
    }
    void finishStop() {
        assert(model.deferredStop==this && isInactive() && provider);
        model.deferredStop=nullptr;stop(provider);detach(provider);release();
    }
    unsigned getState() const {return state;}
    void registerService() {
        assert(!pending && !(state&kIOServiceRegisteredState));
        ++model.reg;
        if(model.delayed) pending=true;
        else state|=kIOServiceRegisteredState;
    }
    void finishMatching() {
        assert(pending && !isInactive());
        pending=false;
        state|=kIOServiceRegisteredState;
    }
    void retain() {++refs;}
    void release() {assert(refs);if(!--refs) delete this;}
};
class IOHIDEventService : public IOService {
    IOWorkLoop *retainedLoop=nullptr;
protected:
    bool setProperty(const char *name,UInt32 bits,unsigned width) {
        if(!__builtin_strcmp(name,"HIDScrollResolution")) {
            assert(getPrimaryUsage()==2 && width==32);
            model.scrollResolution=bits;
            return true;
        }
        assert(!__builtin_strcmp(name,"HIDKeyboardSupportedModifiers") && width==32);
        assert(getPrimaryUsage()==6);
        if(model.denyModifiers) return false;
        model.modifiers=bits;
        return true;
    }
    virtual bool handleStart(IOService *) {return model.allowStart;}
    virtual OSString *getTransport() {return nullptr;}
    virtual OSString *getProduct() {return nullptr;}
    virtual UInt32 getPrimaryUsage() {return 0;}
    virtual UInt32 getPrimaryUsagePage() {return 0;}
    virtual UInt32 getReportInterval() {return 0;}
    virtual UInt32 getVendorID() {return 0;}
    virtual UInt32 getProductID() {return 0;}
    virtual UInt32 getVersion() {return 0;}
    void dispatchKeyboardEvent(uint64_t t,unsigned page,int key,bool down) {
        assert(page==7 && getPrimaryUsage()==6 && model.n<16);
        model.events[model.n++]={2,t,key,down,0};
        if(model.capsFeedback && key==0x39 && down) {
            // HID can call back while the physical owner's gate is held.
            // Even requesting that gate here would invert the lock order.
            model.inHidCallback=true;
            assert(setElementValue(8,2,1)==kIOReturnSuccess);
            model.inHidCallback=false;
        }
    }
    void dispatchRelativePointerEvent(uint64_t t,SInt32 x,SInt32 y,UInt32 b,IOOptionBits opts) {
        assert(!opts && model.n<16);model.events[model.n++]={0,t,x,y,b};
    }
    void dispatchScrollWheelEvent(uint64_t t,SInt32 axis1,SInt32 axis2,SInt32 axis3,IOOptionBits opts) {
        assert(!opts && !axis2 && !axis3 && model.n<16);model.events[model.n++]={1,t,axis1,0,0};
    }
    void dispatchScrollWheelEventWithFixed(uint64_t t,SInt32 v,SInt32 h,SInt32 z,IOOptionBits phase) {
        assert(phase && !z && model.n<16);model.events[model.n++]={2,t,v,h,phase};
    }
public:
    ~IOHIDEventService() override {if(retainedLoop) retainedLoop->release();}
    virtual IOReturn setElementValue(UInt32,UInt32,UInt32) {
        ++model.forwarded;
        return kIOReturnUnsupported;
    }
    bool init(OSDictionary *properties) {return properties;}
    bool start(IOService *p) override {
        assert(getWorkLoop() && (getPrimaryUsage()==2 || getPrimaryUsage()==6) && getPrimaryUsagePage()==1);
        retainedLoop=getWorkLoop();
        retainedLoop->retain();
        model.transport=getTransport()->value;
        model.productName=getProduct()->value;
        model.vid=getVendorID();model.pid=getProductID();model.version=getVersion();
        const bool usb=!__builtin_strcmp(model.transport,"USB");
        assert(usb!=model.builtIn && getReportInterval()==(usb?8000:4000));
        if(usb) assert(getPrimaryUsage()==2);
        if(!handleStart(p)) return false;
        // The pinned EventService base requests asynchronous registration.
        // The registered state may be observable only after start returns.
        if(!model.suppress) registerService();
        if(model.initialLED && (model.modifiers&0x01000000u))
            assert(setElementValue(8,2,1)==kIOReturnSuccess);
        if(model.revokeOnStart) *model.revokeOnStart=false;
        ++model.starts;return true;
    }
    void stop(IOService *) override {++model.stops;}
};
#define OSDeclareDefaultStructors(type)
#define OSDefineMetaClassAndStructors(type,base)
#define OSTypeAlloc(type) new type
#define OSDynamicCast(type,ptr) dynamic_cast<type *>(ptr)
