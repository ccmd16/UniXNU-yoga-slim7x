/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
using OSReturn=int;
using IOReturn=int;
enum {kOSReturnSuccess=0,kIOReturnSuccess=0,kIOReturnBadArgument,kIOReturnNoMemory};
enum {kIODirectionNone=0,kIOHIDReportTypeInput=0,kIOServiceSynchronous=0};
class OSString { public: static OSString *withCString(const char *) { return nullptr; } };
class OSObject { public: virtual ~OSObject()=default; void release() { delete this; } };
class IOMemoryDescriptor : public OSObject {
public:
    uint8_t bytes[128];
    size_t length=0;
};
class IOBufferMemoryDescriptor:public IOMemoryDescriptor {
public:
    static IOBufferMemoryDescriptor *withBytes(const void *ptr,size_t n,unsigned) {
        auto *d=new IOBufferMemoryDescriptor;
        assert(n<=sizeof(d->bytes)); memcpy(d->bytes,ptr,n);d->length=n;return d;
    }
};
extern unsigned model_reports,model_stops,model_starts,model_registers,model_ctors,model_attached;
extern bool model_start_ok,model_registrar_ok;
extern uint8_t model_report[8];
inline size_t model_report_bytes=8;
inline bool (*model_descriptor_check)(const uint8_t *,size_t)=nullptr;
struct kmod_info_t { const char *name; };

class IOService : public OSObject {
    bool inactive=false;
    IOService *provider=nullptr;
public:
    bool init() { return true; }
    bool attach(IOService *p) {assert(p && !provider); provider=p; ++model_attached; return true;}
    void detach(IOService *p) {assert(p==provider); provider=nullptr; --model_attached;}
    bool isInactive() const {return inactive;}
    virtual bool start(IOService *) {return true;}
    virtual void stop(IOService *) {}
    bool terminate(unsigned) {inactive=true;stop(provider);detach(provider);return true;}
};
class IOHIDDevice : public IOService {
protected:
    virtual OSString *newProductString() const {return nullptr;}
    virtual OSString *newTransportString() const {return nullptr;}
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **) const=0;
    IOReturn handleReport(IOMemoryDescriptor *report,unsigned type,unsigned) {
        assert(!isInactive() && type==kIOHIDReportTypeInput && report->length==model_report_bytes);
        memset(model_report,0,sizeof(model_report));
        memcpy(model_report,report->bytes,model_report_bytes);++model_reports;return kIOReturnSuccess;
    }
public:
    bool start(IOService *p) override {
        assert(p && model_registers==1 && model_ctors==1);
        if(!model_start_ok) return false;
        IOMemoryDescriptor *descriptor=nullptr;
        assert(newReportDescriptor(&descriptor)==0 && descriptor && descriptor->bytes[0]==0x05 &&
               descriptor->bytes[descriptor->length-1]==0xc0);
        assert(!model_descriptor_check || model_descriptor_check(descriptor->bytes,descriptor->length));
        descriptor->release();
        ++model_starts;return true;
    }
    void stop(IOService *p) override {assert(p);++model_stops;}
};
#define OSDeclareDefaultStructors(type)
#define OSDefineMetaClassAndStructors(type,base)
#define OSTypeAlloc(type) new type
#define OSDynamicCast(type,ptr) dynamic_cast<type *>(ptr)
