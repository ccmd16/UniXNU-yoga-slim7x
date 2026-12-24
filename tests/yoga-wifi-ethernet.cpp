// SPDX-License-Identifier: MIT
// Stand-ins for IOKit and mbuf ownership. All frames and addresses are synthetic.
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
using UInt64=uint64_t;
using UInt32=uint32_t;
using UInt16=uint16_t;
using SInt32=int32_t;
using IOOptionBits=unsigned;
using user_addr_t=uint64_t;
using IOReturn=int;
using task_t=void *;
using ifnet_t=void *;
using errno_t=int;
struct Packet {uint8_t bytes[2050]{};size_t offset=0,size=0;};
using mbuf_t=Packet *;
#include "X1EWifiEthernet.h"
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c,b)
#define OSSafeReleaseNULL(p) do{if(p)(p)->release();(p)=nullptr;}while(false)
#define OSTypeAlloc(T) new T
#define IOLog std::printf
enum {kIOReturnSuccess,kIOReturnUnsupported,kIOReturnNotReady,kIOReturnNoMemory,kIOReturnError,
      kIOReturnBadArgument,kIOReturnNotPrivileged,kIOReturnVMError,kIOReturnOutputSuccess,
      kIONetworkFeatureNoBSDWait,kIOClientPrivilegeAdministrator,kIOMediumIEEE80211Auto,kIOServiceSynchronous,
      kIONetworkLinkValid=1,kIONetworkLinkActive=2,kIOEthernetAddressSize=6,ETHER_HDR_LEN=14};
using IOMediumType=int;
constexpr auto kIOMACAddress="mac";
static bool admin=false;
static unsigned sent,received,freed,flushed,subtype;
static uint8_t mac[6];
void *current_task(){return &admin;}
void *IOMallocData(size_t n){return std::malloc(n);}
void IOFreeData(void *p,size_t){std::free(p);}
mbuf_t mbuf_next(mbuf_t){return nullptr;}
size_t mbuf_maxlen(mbuf_t p){return sizeof(p->bytes);}
size_t mbuf_leadingspace(mbuf_t p){return p->offset;}
size_t mbuf_pkthdr_len(mbuf_t p){return p->size;}
void *mbuf_datastart(mbuf_t p){return p->bytes;}
void *mbuf_data(mbuf_t p){return p->bytes+p->offset;}
void mbuf_setlen(mbuf_t p,size_t n){p->size=n;}
int mbuf_setdata(mbuf_t p,uint8_t *q,size_t n){p->offset=q-p->bytes;p->size=n;return 0;}
void mbuf_pkthdr_setlen(mbuf_t p,size_t n){assert(p->size==n);}
void ifnet_stat_increment_out(ifnet_t,unsigned,unsigned,unsigned){}
void ifnet_stat_increment_in(ifnet_t,unsigned,unsigned,unsigned){}
int ifnet_set_lladdr(ifnet_t,const uint8_t *m,size_t n){assert(n==6);memcpy(mac,m,n);return 0;}
struct OSObject {virtual ~OSObject()=default;void release(){delete this;}};
struct IOService:OSObject {
    bool builtin=false,registered=false;
    std::string role, grants, name, overrideClass, prefix, clientClass;
    bool primary=false;
    unsigned flagSets=0;
    bool setProperty(const char *k,bool b){
        if(!strcmp(k,"IOBuiltin")) builtin=b;
        if(!strcmp(k,"IOPrimaryInterface")) primary=b;
        return true;
    }
    bool setProperty(const char *k,const char *s){
        if(!strcmp(k,"IO80211InterfaceRole")) role=s;
        if(!strcmp(k,"NativeSandboxGrantProcess")) grants=s;
        if(!strcmp(k,"IOInterfaceName")) name=s;
        if(!strcmp(k,"IOInterfaceNamePrefix")) prefix=s;
        if(!strcmp(k,"IOUserClientClass")) clientClass=s;
        if(!strcmp(k,"IOClassNameOverride")) overrideClass=s;
        return true;
    }
    bool setProperty(const char *,void *,int){return true;}
    bool attach(IOService *){return true;}
    void detach(IOService *){}
    virtual bool start(IOService *){return true;}
    virtual void stop(IOService *){}
    void registerService(IOOptionBits options){
        assert(options==kIOServiceSynchronous && builtin && role=="Infrastructure");
        assert(grants=="airportd,sharingd,wifivelocityd,wifip2pd,rapportd,ControlCenter,SystemUIServer,WiFiAgent,System Settings,configd,symptomsd,nesessionmanager,UserEventAgent");
        assert(overrideClass=="IO80211Interface" && primary && prefix=="en");
        assert(clientClass=="X1EWifiUserClient" && flagSets==1);
        registered=true;
    }
};
struct OSDictionary:OSObject {static auto withCapacity(int){return new OSDictionary;}};
struct IONetworkMedium:OSObject {
    static auto medium(int,UInt64){return new IONetworkMedium;}
    static bool addMedium(OSDictionary *,IONetworkMedium *){return true;}
};
struct IOMemoryDescriptor {
    uint8_t *bytes;
    size_t size;
    bool ready=false, failRead=false;
    size_t getLength(){return size;}
    int prepare(){ready=true;return 0;}
    void complete(){ready=false;}
    size_t readBytes(size_t,void *p,size_t n){assert(ready && n<=size);if(failRead)return 0;memcpy(p,bytes,n);return n;}
    size_t writeBytes(size_t,const void *p,size_t n){assert(ready && n<=size);memcpy(bytes,p,n);return n;}
};
struct IOExternalMethodDispatch {};
struct IOExternalMethodArguments {
    void *structureInput{},*structureOutput{};
    IOMemoryDescriptor *structureInputDescriptor{},*structureOutputDescriptor{};
    UInt32 structureInputSize{},structureOutputSize{},structureOutputDescriptorSize{};
};
struct IOUserClient:IOService {
    virtual bool initWithTask(task_t,void *,UInt32){return true;}
    static int clientHasPrivilege(void *,int){return admin?0:kIOReturnNotPrivileged;}
    virtual int clientClose()=0;
    void terminate(){}
    virtual int externalMethod(uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *)=0;
};
struct IONetworkController:IOService {};
struct IONetworkInterface:IOService {
    enum {kInputOptionQueuePacket=1};
    bool ready=false;
    bool init(IONetworkController *){return true;}
    virtual int performCommand(IONetworkController *,unsigned long,void *,void *){return ENOTTY;}
    virtual int newUserClient(task_t,void *,UInt32,IOUserClient **){return kIOReturnUnsupported;}
    virtual int attachToDataLinkLayer(IOOptionBits,void *){ready=true;return 0;}
    UInt16 unit=0;
    virtual UInt16 getUnitNumber() const {return unit;}
    virtual bool isPrimaryInterface() const {return false;} // IOResources has no built-in property
    virtual bool setUnitNumber(UInt16 value) {
        unit=value;
        return setProperty("IOPrimaryInterface",isPrimaryInterface());
    }
    ifnet_t getIfnet(){return ready?this:nullptr;}
    void inputPacket(mbuf_t p,unsigned n,unsigned){assert(p->offset==2 && n==p->size);++received;delete p;}
    void flushInputQueue(){++flushed;}
};
struct IOEthernetInterface:IONetworkInterface {virtual const char *getNamePrefix() const=0;};
struct IOEthernetAddress {uint8_t bytes[6];};
struct OSSymbol {bool isEqualTo(const char *s) const{return !strcmp(s,"x1e-wifi-attach");}};
struct IOEthernetController:IONetworkController {
    IONetworkInterface *iface{};
    bool link=false;
    virtual IOReturn getHardwareAddress(IOEthernetAddress *)=0;
    virtual IOReturn enable(IONetworkInterface *)=0;
    virtual IOReturn disable(IONetworkInterface *)=0;
    virtual UInt32 getFeatures() const=0;
    virtual IONetworkInterface *createInterface()=0;
    virtual UInt32 outputPacket(mbuf_t,void *)=0;
    virtual IOReturn setPromiscuousMode(bool)=0;
    virtual IOReturn setMulticastMode(bool)=0;
    virtual IOReturn setMulticastList(IOEthernetAddress *,UInt32)=0;
    virtual IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *){return 1;}
    bool publishMediumDictionary(OSDictionary *){return true;}
    bool setSelectedMedium(IONetworkMedium *){return true;}
    bool attachInterface(IONetworkInterface **i,bool){*i=iface=createInterface();return iface;}
    void detachInterface(IONetworkInterface *){iface=nullptr;}
    void setLinkStatus(int state,IONetworkMedium *,UInt64){link=state&kIONetworkLinkActive;}
    auto *getCommandGate(){return this;}
    template<class F> void runAction(F f,void *v){f(this,v,nullptr,nullptr,nullptr);}
    mbuf_t allocatePacket(UInt32){return new Packet;}
    void freePacket(mbuf_t p){delete p;++freed;}
};
bool deriveBoardMac(uint8_t *out){out[0]=2;return true;}
#ifndef IFF_UP
#define IFF_UP 0x1
#endif
#include "adapter.inc"
extern "C" bool yoga_netif_flags(IONetworkInterface *i,uint16_t set,uint16_t clear){
    assert(!i->registered && !i->ready && set==IFF_UP && !clear);
    ++i->flagSets;
    return true;
}
static unsigned refused, badPower, ioctlDenied, readPower, powerWritten;
static unsigned rejectedScan, rejectedPower;
extern "C" void yoga_wifi_failure(bool set, int32_t type, int error) {
    if (!set) { assert(type==51 && error==EINVAL); return; }
    assert(set && (error==EPERM || error==EINVAL));
    if (type==86 || type==10) ++rejectedScan;
    if (type==19) ++rejectedPower;
}
extern "C" void yoga_wifi_power_reject(bool via, uint32_t n, int err, bool denied) {
    if (denied) {
        assert(err==EPERM);
        (via ? refused : ioctlDenied)++;
    } else {
        assert(via && err==EINVAL && n==8);
        ++badPower;
    }
}
extern "C" void x1e_set_interface_subtype(IONetworkInterface *,uint32_t s){subtype=s;}
int main(){
    X1EEthernet net;
    assert(net.start(nullptr) && net.builtin && net.link && net.iface->registered);
    assert(net.iface->setUnitNumber(1) && !net.iface->primary);
    assert(net.iface->setUnitNumber(0) && net.iface->primary);
    IOEthernetAddress a{};
    assert(!net.getHardwareAddress(&a) && a.bytes[0]==2);
    IOUserClient *client=nullptr;
    assert(net.grants.empty() && net.overrideClass=="IO80211Controller");
    assert(net.iface->newUserClient(nullptr,nullptr,1,&client)==kIOReturnUnsupported && !client);
    assert(!net.iface->newUserClient(nullptr,nullptr,0,&client) && client);
    IOExternalMethodArguments early{};
    std::vector<uint8_t> raw(0x3c30);
    uint32_t cmd=X1E_SIOCGA80211, word=4, result=0;
    memcpy(raw.data(),&cmd,4);memcpy(raw.data()+raw.size()-16,&word,4);
    early.structureInput=raw.data();early.structureInputSize=raw.size();
    early.structureOutput=&result;early.structureOutputSize=4;
    auto query=[&](){return client->externalMethod(0,&early,nullptr,nullptr,nullptr);};
    assert(query()==kIOReturnNotReady);
    assert(!client->externalMethod(1,&early,nullptr,nullptr,nullptr) && result==1);
    early.structureOutputSize=4;
    assert(net.iface->performCommand(&net,cmd,nullptr,&result)==ENXIO);
    net.outputPacket(new Packet,nullptr);assert(freed==1);
    OSSymbol fn;
    X1EWifiEthernetOps ops{};
    auto attach=[&](){return net.callPlatformFunction(&fn,false,&ops,nullptr,nullptr,nullptr);};
    assert(attach()==kIOReturnBadArgument);
    ops.output=[](mbuf_t p){if(!p->size)return EBUSY;delete p;++sent;return 0;};
    ops.request=[](unsigned long,void *header){
        auto *rq=static_cast<x1e_apple80211req_wire *>(header);
        return rq->req_type==51 && rq->req_len && !rq->req_data ? EINVAL : 0;
    };
    ops.kernelRequest=[](unsigned long code,void *header,void *p,uint32_t n){
        if(n==0x8e8) {
            x1e_apple80211req_wire r;
            memcpy(&r,header,sizeof r);
            assert(code==X1E_SIOCGA80211 && r.req_type==11 && r.req_len==n);
            memset(p,0x5a,n);
            return 0;
        }
        if(n==12) {
            assert(code==X1E_SIOCSA80211 && static_cast<uint32_t *>(p)[2]==1);
            ++powerWritten;
            return 0;
        }
        auto *rq=static_cast<x1e_apple80211req_wire *>(header);
        if (rq->req_type==12) {
            uint8_t caps[23]{};
            caps[2]=caps[5]=0x40;
            memcpy(p,caps,n<sizeof caps?n:sizeof caps);
            rq->req_len=sizeof caps;
            return 0;
        }
        if (rq->req_type==51) {
            assert(code==X1E_SIOCGA80211 && n==rq->req_len);
            if (!n) memcpy(&rq->req_val,"XX\0",4);
            else {
                memcpy(p,"XX",n<3?n:3);
                rq->req_len=3;
            }
            return 0;
        }
        if(rq->req_type==19) {
            assert(code==X1E_SIOCGA80211 && n==4);
            ++readPower;
            memset(p,0,4);
            return 0;
        }
        assert(n==4);memset(p,42,4);return 0;
    };
    assert(!attach() && !net.link);
    uint32_t cc[2]{}, calls=0, scalars=0;
    yoga_wifi_country(cc);
    assert(!cc[0] && !cc[1]);
    auto checkCountry=[&](unsigned requested,unsigned room,unsigned written,unsigned flags,unsigned error) {
        yoga_wifi_country(cc);
        ++calls;
        if ((flags & CountryScalar) && written && !error) ++scalars;
        assert(cc[0]==((room<<16)|requested));
        assert(cc[1]==((scalars<<24)|(calls<<16)|flags|(written<<8)|(error+1)));
    };
    x1e_apple80211req_wire country{};
    country.req_type=51;
    assert(!net.iface->performCommand(&net,cmd,nullptr,&country));
    checkCountry(0,4,4,CountryScalar,0);
    country.req_len=3;
    assert(net.iface->performCommand(&net,cmd,nullptr,&country)==EINVAL);
    checkCountry(3,3,0,CountryNull,EINVAL);
    // Same client after DRIVER_AVAILABLE, no close/reopen required.
    assert(!query() && result==0x2a2a2a2au);
    for (unsigned selector:{2,3,4,8})
        assert(client->externalMethod(selector,&early,nullptr,nullptr,nullptr)==kIOReturnUnsupported);
    for (unsigned selector:{1,5,7}) {
        result=0;
        early.structureOutputSize=4;
        assert(!client->externalMethod(selector,&early,nullptr,nullptr,nullptr));
        assert(result==(selector==1) && early.structureOutputSize==1);
    }
    cmd=X1E_SIOCSA80211;memcpy(raw.data(),&cmd,4);
    assert(query()==kIOReturnNotPrivileged);
    client->clientClose();client->release();
    uint8_t radio[]={6,0,0,0,0,1};
    ops.address(radio);assert(mac[0]==0);
    assert(!net.iface->attachToDataLinkLayer(0,nullptr) && subtype==3 && net.iface->name=="en0");
    net.enable(net.iface);ops.link(1);assert(net.link && !memcmp(mac,radio,6));
    net.outputPacket(new Packet,nullptr);
    auto *tx=new Packet;tx->size=128;net.outputPacket(tx,nullptr);
    assert(sent==1 && freed==2);
    uint8_t rx[128]{};
    ops.input(rx,13);ops.input(rx,2049);ops.input(rx,sizeof rx);
    ops.inputPacket(nullptr,64,[](void *,size_t,void *,size_t){return 1;});
    ops.inputFlush();assert(received==1 && flushed==1 && freed==3);
    assert(net.iface->performCommand(&net,X1E_SIOCSA80211,nullptr,rx)==EPERM);
    x1e_apple80211req_wire blocked{};
    blocked.req_type=19; blocked.req_len=24;
    assert(net.iface->performCommand(&net,X1E_SIOCSA80211,nullptr,&blocked)==EPERM && ioctlDenied==1);
    blocked.req_type=10;
    assert(net.iface->performCommand(&net,X1E_SIOCSA80211,nullptr,&blocked)==EPERM);
    for(bool privileged:{false,true}){
        admin=privileged;
        assert(!net.iface->newUserClient(nullptr,nullptr,0,&client));
        for(unsigned n:{0x3c30,0x3c030}){
            std::vector<uint8_t> input(n);
            IOExternalMethodArguments args{};
            IOMemoryDescriptor in{input.data(),n};
            args.structureInputDescriptor=&in;
            args.structureOutputSize=4;args.structureOutput=rx;
            auto call=[&](unsigned s){return client->externalMethod(s,&args,nullptr,nullptr,nullptr);};
            uint32_t code=X1E_SIOCGA80211,len=4;
            memcpy(input.data(),&code,4);memcpy(input.data()+n-16,&len,4);
            assert(!call(0) && rx[0]==42 && !in.ready);
            // GET 12 reports the full size, even if the caller asked for
            // a shorter prefix. Count capabilities only after the final copy.
            uint32_t caps=12;
            memcpy(input.data()+n-24,&caps,4);
            for (unsigned requested:{2,3,6,23}) {
                memset(rx,0xff,24);
                memcpy(input.data()+n-16,&requested,4);
                args.structureOutputSize=23;
                assert(!call(6) && args.structureOutputSize==requested && rx[requested]==0xff);
                uint32_t wire[8]{};
                yoga_wifi_iouc(wire);
                const unsigned expected=0x80000000u|requested|
                    (requested>=3 ? 1u<<16 : 0u)|(requested>=6 ? 1u<<17 : 0u);
                assert(wire[7]==expected);
            }
            in.failRead=true;
            assert(call(6)==kIOReturnBadArgument && !in.ready);
            in.failRead=false;
            uint32_t other=0;
            memcpy(input.data(),&other,4);
            assert(call(0)==kIOReturnBadArgument);
            memcpy(input.data(),&code,4);
            // Zero-length GET 51 with <=4 output bytes is a scalar.
            // The transport must return its prefix without touching padding.
            uint32_t type=51, written=8, power=1;
            len=0;
            memcpy(input.data()+n-24,&type,4);memcpy(input.data()+n-16,&len,4);
            for (unsigned room:{2,3,4}) {
                memset(rx,0xff,5);
                args.structureOutputSize=room;
                assert(!call(0) && args.structureOutputSize==room);
                assert(!memcmp(rx,"XX\0",room) && rx[room]==0xff);
                checkCountry(0,room,room,CountryClient|CountryScalar,0);
            }
            len=2;
            memcpy(input.data()+n-16,&len,4);
            memset(rx,0xff,5);
            IOMemoryDescriptor countryOutput{rx,5};
            args.structureOutputDescriptor=&countryOutput;
            args.structureOutputDescriptorSize=5;
            assert(!call(6) && args.structureOutputDescriptorSize==2 && !memcmp(rx,"XX",2) && rx[2]==0xff);
            checkCountry(2,5,2,CountryClient,0);
            args.structureOutputDescriptor=nullptr;
            len=0xffffffff;
            memcpy(input.data()+n-16,&len,4);
            assert(call(6)==kIOReturnBadArgument);
            checkCountry(65535,4,0,CountryClient|CountryOversize,EINVAL);
            type=11;
            len=0; // GET 11 can supply the full record size via the output descriptor.
            memcpy(input.data()+n-24,&type,4);memcpy(input.data()+n-16,&len,4);
            std::vector<uint8_t> reply(0x8e8+1);
            IOMemoryDescriptor out{reply.data(),reply.size()-1};
            args.structureOutputDescriptor=&out;
            args.structureOutputDescriptorSize=out.size;
            assert(!call(6) && !out.ready && !in.ready && args.structureOutputDescriptorSize==0x8e8);
            assert(reply[0]==0x5a && reply[0x8e7]==0x5a && !reply[0x8e8]);
            args.structureOutputDescriptor=nullptr;
            type=0;len=4;
            memcpy(input.data()+n-24,&type,4);memcpy(input.data()+n-16,&len,4);
            code=X1E_SIOCSA80211;memcpy(input.data(),&code,4);
            assert(call(6)==(admin?kIOReturnSuccess:kIOReturnNotPrivileged));
            if(!admin) {
                type=86;
                memcpy(input.data()+n-24,&type,4);
                assert(call(6)==kIOReturnNotPrivileged);
            }
            type=19;len=24;
            memcpy(input.data()+n-24,&type,4);memcpy(input.data()+n-16,&len,4);
            memcpy(input.data()+4,&written,4);
            assert(call(6)==kIOReturnBadArgument);
            written=12;
            memcpy(input.data()+4,&written,4);memcpy(input.data()+16,&power,4);
            assert(call(6)==(admin?kIOReturnSuccess:kIOReturnNotPrivileged));
            code=X1E_SIOCGA80211; memcpy(input.data(), &code, 4);
            written=0;memcpy(input.data()+4,&written,4);
            args.structureOutputSize=4;memset(rx,0xff,4);
            assert(!call(0) && !rx[0] && !rx[3] && args.structureOutputSize==4);
            assert(call(2)==kIOReturnUnsupported);
            --in.size;assert(call(0)==kIOReturnBadArgument);
        }
        client->clientClose();client->release();
    }
    assert(badPower==4 && readPower==4 && refused==2 && powerWritten==2);
    assert(rejectedScan==3 && rejectedPower==7);
    uint32_t counts[4];
    yoga_wifi_access(counts);
    assert(counts[0]==3 && counts[1]==1 && counts[2]==1 && counts[3]==3);
    uint32_t trace[8]{};
    yoga_wifi_iouc(trace);
    assert(trace[0]==0x1ffu && trace[1]==8 && trace[2]==1);
    assert(trace[3]==4 && trace[4]==4 && trace[5]==4);
    assert(trace[6]==15 && trace[7]==0x80030017u);
    ops.link(0);assert(!net.link);
    net.stop(nullptr);assert(!gEth && !gWifiOutput);
    std::puts("PASS en0 boot identity, attach, deferred MAC, link, TX/RX, Apple80211 GET/SET and cleanup");
}
