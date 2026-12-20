/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaQup0ResourceClaim.h"
#ifndef YOGA_IRQ_HOST_TEST
#include <mach/vm_param.h>
#include <kern/task.h>
#endif

// The permanent ArmCpu trampoline masks its exclusive *parent* source before
// calling notify(). No TLMM, QUP, IOKit registry or locking operations in the
// hard interrupt. Release drains in-flight callbacks before returning.
extern "C" {
void *armcpu_yoga_kbd_irq_domain();
bool armcpu_yoga_kbd_irq_owned(void *,IOService *,uint32_t);
bool armcpu_yoga_gpio67_claim(IOService *,void (*)(void *),void *);
bool armcpu_yoga_gpio67_owned(IOService *);
bool armcpu_yoga_gpio67_rearm(IOService *);
bool armcpu_yoga_gpio67_quiesce(IOService *);
bool armcpu_yoga_gpio67_release(IOService *,bool);
bool yoga_safe_mmio_wr32(volatile uint32_t *,uint32_t,uint64_t *);
}

namespace yoga::keylease {

// Yoga 83ED: GPIO67 active low -> PDC88 -> SPI563 (INTID595), level high.
// TLMM SPI208 is a different shared interrupt. Never enable it here.
// Sources: Linux pinctrl-x1e80100.c, pinctrl-msm.c, qcom-pdc.c, hamoa.dtsi
// and x1e80100-lenovo-yoga-slim7x.dts. Notification follows SnapI2CHID
// (sqlsec/Snapdragon-Hackintosh b7eb8dd7), with a revocable child lease.
struct Gpio67Domain {
    enum Result : uint16_t {
        Ok=0, Denied=7, PdcBusy=8, PinBusy=9, ParentBusy=10,
        CommitFailed=11, OtherLine=12, Unrestored=13, ArmFailed=14, Drain=16
    };
    // Stable, content-free diagnostics for the first failed arm check. Keep
    // the Result ABI and the cleanup result separate. Only the work loop
    // updates these fields; no register may be sampled again to classify it.
    enum class Stage : uint8_t {
        None=0, OpenType=1, OpenBank=2, OpenConfig=3, OpenCheck=4, OpenParent=5,
        BeginCheck=6, WatchCheck=7, FinishCheck=8, ArmSample=9, ArmLevel=10,
        AckCheck=11, AckWrite=12, AckReadback=13, AckResample=14, AckLevel=15, ArmParent=16
    };
    enum class Cause : uint8_t {
        None=0, InvalidState=1, Lease=2, Read=3, Write=4, Pin=5, PdcInfo=6,
        Config=7, Bank=8, Attention=9, Sticky=10, Parent=11, Pending=12
    };
    Stage stage=Stage::None;
    Cause cause=Cause::None;
    bool reject(Cause why) {
        if(cause==Cause::None) cause=why;
        return false;
    }
    uint16_t armFailure() const {
        return stage==Stage::None || cause==Cause::None ? 0 :
               uint16_t(stage)|(uint16_t(cause)<<8);
    }
    // IRQ_PARAM and VERSION reside in a separate page, always read-only.
    // Only the DRV2 page containing IRQ_CFG[88] and the X1E bank alias can
    // become writable, and only after the unique parent and QUP claims.
    static constexpr char property[]="yoga-keyboard-irq-domain";
    static constexpr uint32_t topology[]={2,KbdPin,8,208,88,563};
    static constexpr uint64_t pdcWindow[]={0x0b220000,0x2000};
    static constexpr uint32_t apOwner[]={88,2,24};
    static constexpr uint32_t bankBit=1u<<24, cfgOffset=0x110+4*88;
    static constexpr uint32_t bankRead=0x18,bankWrite=0x10;
    static_assert(KbdPin==67 && ResourceClaim::AttentionAddress==0x0f143000 &&
                  ResourceClaim::AttentionSize==4096 && ResourceClaim::ControllerIntid==405);
    static_assert(apOwner[0]==apOwner[1]*32+apOwner[2] &&
                  522+(apOwner[0]-47)==563 && 563+32==595);

    ResourceClaim *claim=nullptr;
    IOService *owner=nullptr;
    IOMemoryMap *config=nullptr,*info=nullptr;
    uint32_t version=0,params=0,pinCtl=0,pinCfg=0,baseline=0,current=0;
    bool reserved=false,enabled=false,uncertain=false;
    // Work-loop state only. A type-change artifact or an interrupt whose
    // report the timer already read cannot qualify a fresh state query.
    bool consumedLatch=false, freshLatch=false;

    static void notify(void *context) {
        static_cast<IOInterruptEventSource *>(context)->interruptOccurred(nullptr,nullptr,0);
    }
    static bool view(IOMemoryMap *m,uint64_t pa,bool rw) {
        if(!m || m->getLength()!=4096 || !m->getVirtualAddress() ||
           (m->getVirtualAddress()&4095u) || m->getVirtualAddress()>UINTPTR_MAX-4096)
            return false;
        const auto options=m->getMapOptions();
        IOByteCount span=0;
        return m->getAddressTask()==kernel_task &&
               (options&kIOMapCacheMask)==kIOMapInhibitCache &&
               bool(options&kIOMapReadOnly)!=rw &&
               m->getPhysicalSegment(0,&span,kIOMemoryMapperNone)==pa && span>=4096;
    }
private:
    static bool binding(const ResourceClaim &r) {
        return PAGE_SIZE==4096 && !r.quarantined && r.irq.domain &&
            r.irq.domain==armcpu_yoga_kbd_irq_domain() &&
            r.irq.stillMaskedOwner==armcpu_yoga_kbd_irq_owned &&
            r.client->getProvider()==r.provider && r.keyboardGpio && ResourceClaim::match(r.provider) &&
            !r.provider->getProperty("yoga-keyboard-pdc-ro") &&
            !r.provider->getProperty("yoga-keyboard-irq-service") &&
            ResourceClaim::property(r.provider,property,topology,sizeof(topology)) &&
            ResourceClaim::property(r.provider,"yoga-keyboard-pdc-ap",pdcWindow,sizeof(pdcWindow)) &&
            ResourceClaim::property(r.provider,"yoga-keyboard-pdc-owner",apOwner,sizeof(apOwner));
    }
public:
    static bool matches(const ResourceClaim &r) {
        // Before installing the child the ordinary QUP check stands alone.
        return r.providerHeld() && binding(r) &&
               r.irq.stillMaskedOwner(r.irq.domain,r.client,ResourceClaim::ControllerIntid);
    }
    bool authorized() const {
        // Only this exact native domain is eligible. ArmCpu::attached ->
        // eligible checks gYogaKbdMaskedOwner and yogaKbdGicReadOnly(false)
        // for INTID405 under the same SPI lock as the live INTID595 checks.
        // Take that joint lock once for EACH access, never across accesses.
        return reserved && claim && owner==claim->client && claim->providerHeld() && binding(*claim) &&
               armcpu_yoga_gpio67_owned(owner);
    }
private:
    bool read(IOMemoryMap *m,uint32_t offset,uint32_t &out) {
        if(uncertain || !m || (offset&3u) || offset>4092 || !claim)
            return reject(Cause::InvalidState);
        if(!(reserved ? authorized() : matches(*claim))) return reject(Cause::Lease);
        auto *reg=reinterpret_cast<const volatile uint32_t *>(m->getVirtualAddress()+offset);
        uint64_t esr=0;
        return (yoga_safe_mmio_rd32(reg,&out,&esr) && !esr) || reject(Cause::Read);
    }
    // Reject prior pending state and any enabled TLMM child. A pre-existing
    // RAW_STATUS_EN can latch new key transitions even with forwarding off
    // (pinctrl-msm.c, msm_gpio_irq_mask). Leave such a local latch alone.
    bool pinReady(bool initial) {
        uint32_t ctl=0,pin=0,latched=0;
        auto *m=claim->keyboardGpio;
        if(!read(m,0,ctl) || (ctl&((15u<<2)|(1u<<9))) ||
           ((ctl&(1u<<11)) && !(ctl&(1u<<12))) ||
           !read(m,8,pin) || (pin&1u) || !read(m,12,latched) ||
           (latched && (initial || !(pin&16u) || latched!=1u))) return reject(Cause::Pin);
        if(initial) {pinCtl=ctl;pinCfg=pin;}
        return (ctl==pinCtl && pin==pinCfg) || reject(Cause::Pin);
    }
    bool banked() const {return (version>>8)!=0x302;}
    uint32_t mask() const {return banked()?8u:16u;}
    uint32_t status() const {return mask()<<1;}
    uint32_t online() const {return banked()?0u:8u;}
    static constexpr uint32_t typeMask=7;
    uint32_t dormant() const {return baseline&mask();}
    bool knownDisabled(uint32_t cfg) const {
        // qcom-pdc.c enum pdc_irq_config_bits. No reserved bits, no
        // pre-existing GPIO_STATUS or v3.2 IRQ_ENABLE are admitted.
        if(cfg&~(mask()|typeMask)) return false;
        switch(cfg&typeMask) {
            case 0: case 2: case 4: case 6: case 7: return true;
            default: return false;
        }
    }
    bool identify(bool initial) {
        uint32_t rev=0,param=0;
        if(!read(info,0,rev) ||
           ((rev>>8)!=0x300 && (rev>>8)!=0x301 && (rev>>8)!=0x302) ||
           !read(info,12,param)) return reject(Cause::PdcInfo);
        // Only GPIO-class hwirqs may use the masked/latching path.
        const uint32_t first=param&255u,count=(param>>8)&255u;
        if(!first || first>88 || first+count<=88 || first+count>256) return reject(Cause::PdcInfo);
        if(initial) {version=rev;params=param;}
        return (version==rev && params==param) || reject(Cause::PdcInfo);
    }
    bool state(uint32_t &cfg,uint32_t &bank) {
        if(!read(config,cfgOffset,cfg) || (cfg&~status())!=current) return reject(Cause::Config);
        if(!banked()) return bool(cfg&8u)==enabled || reject(Cause::Config);
        return (read(config,bankRead,bank) && bool(bank&bankBit)==enabled) || reject(Cause::Bank);
    }
    bool sample(uint32_t &cfg,uint32_t &bank) {
        // pinReady starts with read(), which revalidates the full binding
        // and both IRQ owners before touching even the first TLMM word.
        if(!uncertain && reserved && claim && pinReady(false) && identify(false) &&
           state(cfg,bank)) return true;
        uncertain=true;
        return reject(Cause::InvalidState);
    }
    // The AP PDC has a single writer in this profile. Its IRQ reservation
    // lasts until release; this controller's workloop gate also serializes
    // timer, IRQ, stop and shutdown. The ISR never touches PDC. A second
    // AP writer would require moving this RMW under a common controller.
    bool store(uint32_t offset,uint32_t value) {
        if(uncertain) return reject(Cause::InvalidState);
        if(!authorized()) return reject(Cause::Lease);
        if(offset!=cfgOffset && offset!=bankWrite) return reject(Cause::InvalidState);
        uint64_t esr=0;
        auto *reg=reinterpret_cast<volatile uint32_t *>(config->getVirtualAddress()+offset);
        uncertain=true;
        if(!yoga_safe_mmio_wr32(reg,value,&esr) || esr) return reject(Cause::Write);
        uncertain=false;
        return true;
    }
    bool setBank(bool on) {
        uint32_t cfg=0,before=0,again=0,after=0;
        if(!banked() || enabled==on || !sample(cfg,before) ||
           !read(config,bankRead,again) || again!=before) return reject(Cause::Bank);
        // Hamoa RTL erratum: reads use bank 2, writes target the bank 0
        // alias in this SAME AP DRV. Never touch the previous client.
        const uint32_t next=before^bankBit;
        if(!store(bankWrite,next)) return false;
        enabled=on;
        return (state(cfg,after) && after==next) || reject(Cause::Bank);
    }
    // GPIO67 is active low. Change IRQ_CFG[88].TYPE only in the disabled
    // state, with our exclusive parent masked. Preserve the original MASK.
    // Changing polarity can itself produce a wake (qcom-pdc.c set_type).
    // Never clear parent pending bits or consume an arriving key here.
    bool trigger(bool restore) {
        uint32_t cfg=0,bank=0;
        const auto from=restore?dormant():baseline;
        const auto to=restore?baseline:dormant();
        if(enabled || current!=from || !knownDisabled(baseline)) return reject(Cause::InvalidState);
        if(!authorized()) return reject(Cause::Lease);
        if(claim->attentionLevel()!=0) return reject(Cause::Attention);
        if(!sample(cfg,bank) || cfg!=from) return reject(Cause::Pending);
        if(claim->attentionLevel()!=0) return reject(Cause::Attention);
        if(!store(cfgOffset,to)) return false;
        current=to;
        // A fresh status on admission goes to the ordinary work loop.
        // On release a new latch prevents a clean handoff. Leave it alone.
        return sample(cfg,bank) && (!restore || cfg==baseline);
    }
    // Normal enable, mask and W0C updates cannot change TYPE.
    bool setConfig(uint32_t next,bool ack=false,bool *cleared=nullptr) {
        uint32_t cfg=0,bank=0;
        if(cleared) *cleared=false;
        if((current&typeMask) || (next!=online() && next!=dormant()) ||
           (ack && next!=current) || !sample(cfg,bank)) return reject(Cause::InvalidState);
        if(ack && !(cfg&status())) {
            if(cleared) *cleared=true;
            return true;
        }
        if(!ack && current==next) return true;
        if(ack) stage=Stage::AckWrite;
        if(!store(cfgOffset,next|(ack?0u:cfg&status()))) return false;
        current=next;
        if(!banked()) enabled=bool(next&8u);
        if(ack) stage=Stage::AckReadback;
        if(!state(cfg,bank)) return false;
        if(cleared) *cleared=ack && !(cfg&status());
        return true;
    }
public:
    bool checkArmed(bool *latched=nullptr,Stage at=Stage::WatchCheck) {
        uint32_t cfg=0,bank=0;
        stage=at;
        if(!enabled || current!=online() || !sample(cfg,bank)) return reject(Cause::InvalidState);
        if(latched) *latched=(cfg&status())!=0;
        return true;
    }
    Result arm(bool &verified,uint16_t *relatches=nullptr) {
        uint32_t cfg=0,bank=0;
        verified=false;
        stage=Stage::ArmSample;
        if(!enabled || current!=online() || !sample(cfg,bank)) {
            reject(Cause::InvalidState);
            return CommitFailed;
        }
        if(cfg&status()) {
            // Secondary mode holds a level until cleared. In pass-through
            // mode there is no latch. Never clear a still-asserted source.
            stage=Stage::ArmLevel;
            const int low=claim->attentionLevel();
            if(low>0) return Drain;
            if(low<0) {
                reject(Cause::Attention);
                uncertain=true;
                return CommitFailed;
            }
            bool cleared=false;
            stage=Stage::AckCheck;
            if(!setConfig(current,true,&cleared)) {
                uncertain=true;
                return CommitFailed;
            }
            stage=Stage::AckResample;
            if(!sample(cfg,bank)) {
                uncertain=true;
                return CommitFailed;
            }
            if(cfg&status()) {
                // A verified clear followed by a new status is a second
                // edge, even when the pin already returned high. Keep the
                // parent masked for one ordinary work-loop drain. A sticky
                // bit with no witnessed clear still fails closed on high.
                stage=Stage::AckLevel;
                const int next=claim->attentionLevel();
                if(next>0 || (next==0 && cleared)) {
                    if(cleared && relatches && *relatches!=UINT16_MAX) ++*relatches;
                    freshLatch=false;
                    consumedLatch=true;
                    return Drain;
                }
                // Sticky means no clear was observed. A short second pulse
                // that preceded the first readback cannot be excluded.
                reject(next<0 ? Cause::Attention : Cause::Sticky);
                uncertain=true;
                return CommitFailed;
            }
            verified=freshLatch;
        }
        freshLatch=consumedLatch=false;
        stage=Stage::ArmParent;
        if(!authorized()) {reject(Cause::Lease);uncertain=true;}
        else if(armcpu_yoga_gpio67_rearm(owner)) return Ok;
        else reject(Cause::Parent);
        verified=false;
        return ArmFailed;
    }
    Result open(ResourceClaim &r,IOInterruptEventSource *wake) {
        if(!wake || !matches(r) || !view(r.keyboardGpio,ResourceClaim::AttentionAddress,false))
            return Denied;
        claim=&r;owner=r.client;
        if(!pinReady(true) || r.attentionLevel()!=0) return PinBusy;
        constexpr IOOptionBits rw=IOOptionBits(kIOMapAnywhere)|IOOptionBits(kIOMapInhibitCache);
        constexpr IOOptionBits ro=rw|IOOptionBits(kIOMapReadOnly);
        info=ResourceClaim::mapPrivate(pdcWindow[0]+4096,4096,ro);
        if(!view(info,pdcWindow[0]+4096,false) || !identify(true)) return PdcBusy;
        config=ResourceClaim::mapPrivate(pdcWindow[0],4096,ro);
        uint32_t bank=0;
        if(!view(config,pdcWindow[0],false) || !read(config,cfgOffset,baseline) ||
           !knownDisabled(baseline) || (banked() && (!read(config,bankRead,bank) || (bank&bankBit))))
            return PdcBusy;
        current=baseline;
        config->release();
        config=nullptr;
        if(!matches(r) || !armcpu_yoga_gpio67_claim(owner,notify,wake)) return ParentBusy;
        reserved=true;
        if(!authorized()) return Denied;
        config=ResourceClaim::mapPrivate(pdcWindow[0],4096,rw);
        uint32_t cfg=0;
        if(!view(config,pdcWindow[0],true) || !authorized() || !pinReady(false) ||
           !identify(false) || !state(cfg,bank) || cfg!=baseline || r.attentionLevel()!=0)
            return PdcBusy;
        stage=Stage::OpenType;
        if((baseline&typeMask) && !trigger(false)) {uncertain=true;return CommitFailed;}
        stage=Stage::OpenBank;
        if(banked() && !setBank(true)) {uncertain=true;return CommitFailed;}
        stage=Stage::OpenConfig;
        if(!setConfig(online())) {uncertain=true;return CommitFailed;}
        // A real assertion during admission should be delivered normally:
        // leave any fresh latch alone until the FIFO has been serviced.
        if(!checkArmed(&consumedLatch,Stage::OpenCheck)) return ArmFailed;
        stage=Stage::OpenParent;
        if(armcpu_yoga_gpio67_rearm(owner)) return Ok;
        reject(Cause::Parent);
        return ArmFailed;
    }
    Result begin() {
        // The dedicated parent has already masked this source. The timer
        // can win a race and drain the report before this action. A high
        // line without a PDC latch is therefore valid in pass-through mode.
        if(!checkArmed(&freshLatch,Stage::BeginCheck)) return Denied;
        freshLatch=freshLatch && !consumedLatch;
        return Ok;
    }
    bool close() {
        const bool quiet=!reserved || armcpu_yoga_gpio67_quiesce(owner);
        bool restored=quiet && !uncertain;
        if(restored && reserved && (enabled || current!=baseline)) {
            uint32_t cfg=0,bank=0;
            restored=(!banked() || !enabled || setBank(false)) &&
                     setConfig(dormant()) && sample(cfg,bank);
            if(restored && (cfg&status()))
                restored=claim->attentionLevel()==0 && setConfig(dormant(),true) && sample(cfg,bank);
            restored=restored && !enabled && cfg==dormant();
            if(restored && (baseline&typeMask)) restored=trigger(true);
        }
        // Release always runs to retire callback pointers, including when
        // the child is quarantined. A failed parent restore is sticky too.
        if(reserved && !armcpu_yoga_gpio67_release(owner,restored)) restored=false;
        if(config) config->release();
        if(info) info->release();
        *this=Gpio67Domain{};
        return restored;
    }
};
} // namespace yoga::keylease
