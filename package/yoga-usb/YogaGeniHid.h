// SPDX-License-Identifier: MIT
#pragma once
#include "YogaHidReadiness.h"
#include "YogaInputWire.h"

namespace yoga::input {

// Qualcomm GENI polled FIFO command path. This class does not map the
// hardware, select a firmware protocol, enable clocks, change packing/IRQs
// or reset an engine. Only a caller with verified, exclusive, serialized
// ownership and safe MMIO can provide the Bus interface. A failed transaction
// latches the transport closed until the owner retires it. No implicit retry.
template <typename Bus>
class GeniHid {
    Bus &bus;
    bool closed = false;
    static constexpr uint32_t Fw = 0x068, Clock = 0x048, InterfaceDisable = 0x064;
    static constexpr uint32_t TxLen = 0x26c, RxLen = 0x270, Command = 0x600;
    static constexpr uint32_t Irq = 0x610, Clear = 0x618, Tx = 0x700, Rx = 0x780, RxStatus = 0x804;
    static constexpr uint32_t Done = 1, RxCountMask = 0x01ffffffu;
    static constexpr uint32_t EventMask = Done | (1u<<26) | (1u<<27) | (1u<<30);
    static constexpr uint32_t FaultMask = 0x3300360eu | (0x3fu<<9);
    static constexpr uint32_t StopStretch = 1u<<2;
    bool allowed(Endpoint d) {
        return (d.address == kYogaKeyboard.address && d.descriptorRegister == kYogaKeyboard.descriptorRegister) ||
               (d.address == kYogaTouchpad.address && d.descriptorRegister == kYogaTouchpad.descriptorRegister);
    }
    bool rd(unsigned r, uint32_t &v) {return bus.exclusive() && bus.read(r,v);}
    bool wr(unsigned r, uint32_t v) {return bus.exclusive() && bus.write(r,v);}
    bool fail() {closed=true;return false;}
    bool ready() {
        uint32_t fw, c, f;
        return !closed && rd(Fw,fw) && rd(Clock,c) && rd(InterfaceDisable,f) &&
            !geniReadiness(fw,c,f,[&](unsigned o,uint32_t &v){return rd(o,v);}).offset;
    }
    bool end(uint32_t irq) {return wr(Clear,irq & EventMask);}
    bool writeRegister(uint8_t device,uint16_t reg) {
        if (!wr(TxLen,2) || !wr(Command,(1u<<27) | (uint32_t(device)<<9) | StopStretch) ||
            !wr(Tx,reg)) return fail();
        const uint64_t started=bus.micros();
        for (unsigned polls=0;polls<1500 && bus.micros()-started<30000;++polls) {
            uint32_t irq;
            if (!rd(Irq,irq) || (irq & FaultMask)) return fail();
            if (irq & Done) return end(irq) || fail();
            bus.pause();
        }
        return fail();
    }
    bool readBytes(uint8_t device,uint8_t *out,size_t size) {
        if (!wr(RxLen,uint32_t(size)) || !wr(Command,(2u<<27) | (uint32_t(device)<<9))) return fail();
        size_t moved=0;
        const uint64_t started=bus.micros();
        for (unsigned polls=0;polls<1500 && bus.micros()-started<30000;++polls) {
            uint32_t irq, fifo;
            if (!rd(Irq,irq) || (irq & FaultMask) || !rd(RxStatus,fifo)) return fail();
            unsigned queued=fifo & RxCountMask;
            if (queued>(size-moved+3)/4) return fail();
            while(queued--) {
                uint32_t word;
                if (!rd(Rx,word)) return fail();
                for (unsigned byte=0;byte<4 && moved<size;++byte)
                    out[moved++]=uint8_t(word>>(byte*8));
            }
            if (irq & Done) {
                if (moved==size) return end(irq) || fail();
                // A final RX word may race Done, but never acknowledge Done
                // or publish this partial packet before all requested bytes.
            }
            bus.pause();
        }
        return fail();
    }
public:
    explicit GeniHid(Bus &owner):bus(owner) {}
    bool failed() const {return closed;}
    bool readRegister(Endpoint d,uint16_t reg,uint8_t *out,size_t size) {
        if (!out || !size || size>kMaxDescriptor || !allowed(d) || !ready()) return false;
        return writeRegister(d.address,reg) && readBytes(d.address,out,size);
    }
    bool enumerate(Endpoint d,uint8_t *desc,size_t capacity,HidDescriptor &hid,Layout &layout) {
        HidDescriptor candidate{};
        if (!enumerateI2cHid(d,[&](uint8_t device,uint16_t reg,uint8_t *bytes,size_t len){
            return device==d.address && readRegister(d,reg,bytes,len);
        },desc,capacity,candidate) || !inputLayout(desc,candidate.reportBytes,layout)) return false;
        for (auto length : layout.bytes) if (unsigned(length)+2>candidate.inputBytes) return false;
        hid=candidate;
        return true;
    }
    Frame readInput(Endpoint d,const HidDescriptor &hid,const Layout &layout,
                    uint8_t *wire,size_t room,size_t &payloadBytes) {
        payloadBytes=0;
        if (!wire || hid.inputBytes<3 || hid.inputBytes>kMaxInput || room<hid.inputBytes ||
            !allowed(d) || !ready() || !readBytes(d.address,wire,hid.inputBytes))
            return Frame::Invalid;
        return i2cInputFrame(wire,hid.inputBytes,hid,layout,payloadBytes);
    }
};
}
