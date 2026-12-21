// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace yoga::input {

inline uint16_t little16(const uint8_t *p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

struct Endpoint {
    uint8_t address;
    uint16_t descriptorRegister;
};
constexpr Endpoint kYogaKeyboard{0x3a, 0x01};
constexpr Endpoint kYogaTouchpad{0x2c, 0x20};
constexpr size_t kMaxDescriptor = 4096;
constexpr size_t kMaxInput = 256;

struct HidDescriptor {
    uint16_t reportBytes, reportRegister, inputRegister, inputBytes;
};
inline bool decodeHidDescriptor(const uint8_t *buf, size_t length, HidDescriptor &out) {
    if (!buf || length != 30 || little16(buf) != 30 || little16(buf+2) != 0x0100)
        return false;
    const HidDescriptor proposed{little16(buf+4), little16(buf+6), little16(buf+8), little16(buf+10)};
    if (!proposed.reportBytes || proposed.reportBytes > kMaxDescriptor || !proposed.reportRegister ||
        !proposed.inputRegister || proposed.inputBytes < 3 || proposed.inputBytes > kMaxInput)
        return false;
    out = proposed;
    return true;
}

// No power change, reset, compatibility-mode command or input deliver occurs
// here. A caller must hold the qualified bus and implement the same 16-bit
// register-address repeated-start read for both requests.
template <typename ReadRegister>
bool enumerateI2cHid(Endpoint endpoint, ReadRegister read,
                     uint8_t *report, size_t room, HidDescriptor &out) {
    if (!report || (endpoint.address != kYogaKeyboard.address &&
                    endpoint.address != kYogaTouchpad.address)) return false;
    if ((endpoint.address == kYogaKeyboard.address &&
         endpoint.descriptorRegister != kYogaKeyboard.descriptorRegister) ||
        (endpoint.address == kYogaTouchpad.address &&
         endpoint.descriptorRegister != kYogaTouchpad.descriptorRegister)) return false;
    uint8_t raw[30];
    HidDescriptor tentative{};
    if (!read(endpoint.address, endpoint.descriptorRegister, raw, sizeof(raw)) ||
        !decodeHidDescriptor(raw, sizeof(raw), tentative) || room < tentative.reportBytes ||
        !read(endpoint.address, tentative.reportRegister, report, tentative.reportBytes)) return false;
    out = tentative;
    return true;
}

struct Layout {
    uint16_t bytes[256]{};
    bool numbered = false;
};

// Compute the input wire sizes from actual HID global and main items. Constant
// fields and multiple Input items count too; Output/Feature never affect the
// input length. Fail closed on truncation, overflow and ambiguous ID layouts.
inline bool inputLayout(const uint8_t *desc, size_t length, Layout &out) {
    if (!desc || !length || length > kMaxDescriptor) return false;
    struct Globals { uint32_t size = 0, count = 0, id = 0; };
    Globals g{}, stack[4]{};
    uint16_t bits[256]{};
    unsigned depth = 0, collections = 0;
    bool any = false, numberedInput = false, unnumberedInput = false;
    for (size_t i=0; i<length;) {
        const uint8_t code = desc[i++];
        if (code == 0xfe) {  // No standard short global meanings in a long item.
            if (length-i < 2) return false;
            const unsigned n = desc[i];
            i += 2;
            if (length-i < n) return false;
            i += n;
            continue;
        }
        const unsigned encoded = code & 3u;
        const unsigned size = encoded == 3 ? 4 : encoded;
        if (length-i < size) return false;
        uint32_t value = 0;
        for (unsigned b=0; b<size; ++b) value |= uint32_t(desc[i++]) << (b*8);
        switch (code & 0xfcu) {
            case 0x74: if (!size || !value || value > kMaxInput*8) return false; g.size = value; break;
            case 0x94: if (!size || !value || value > kMaxInput*8) return false; g.count = value; break;
            case 0x84: if (size != 1 || !value) return false; g.id = value; break;
            case 0xa4: if (size || depth == 4) return false; stack[depth++] = g; break;
            case 0xb4: if (size || !depth) return false; g = stack[--depth]; break;
            case 0xa0: if (size != 1 || ++collections > 64) return false; break;
            case 0xc0: if (size || !collections) return false; --collections; break;
            case 0x80: {
                if (!size || !collections || !g.size || !g.count) return false;
                const uint32_t total = bits[g.id] + g.size*g.count;
                if (total > (kMaxInput-2u-(g.id ? 1u : 0u))*8u) return false;
                bits[g.id] = uint16_t(total);
                any = true;
                if (g.id) numberedInput = true; else unnumberedInput = true;
                if (numberedInput && unnumberedInput) return false;
                break;
            }
            default: break;
        }
    }
    if (!any || depth || collections) return false;
    out = {};
    out.numbered = numberedInput;
    for (unsigned i=0;i<256;++i)
        if (bits[i]) out.bytes[i] = uint16_t((bits[i]+7)/8 + (i ? 1 : 0));
    return true;
}

enum class Frame { Invalid, ResetAcknowledged, Input };
inline Frame i2cInputFrame(const uint8_t *wire, size_t available, const HidDescriptor &hid,
                            const Layout &layout, size_t &payloadBytes) {
    payloadBytes = 0;
    if (!wire || available < 2 || hid.inputBytes > kMaxInput) return Frame::Invalid;
    const unsigned length = little16(wire);
    if (length == 0) return Frame::ResetAcknowledged; // never forward to HID layer
    if (length < 3 || length > available || length > hid.inputBytes) return Frame::Invalid;
    const unsigned id = layout.numbered ? wire[2] : 0;
    if ((layout.numbered && !id) || layout.bytes[id] != length-2) return Frame::Invalid;
    payloadBytes = length-2;
    return Frame::Input;
}

struct BootInput {
    // USB HID 1.11 Appendix B limits this to the known boot interface protocol.
    enum Protocol : uint8_t { Keyboard = 1, Mouse = 2 };
    uint8_t configuration, interfaceNumber, endpoint, interval, protocol;
    uint16_t packetBytes;
};

// Choose an alternate-zero HID boot interface without guessing endpoints or
// treating a hub or a signed-in device as a keyboard. This only consumes the
// configuration descriptor returned by normal USB control enumeration.
inline bool usbBootInput(const uint8_t *config, size_t n, BootInput &out, uint8_t wanted=0) {
    if (!config || n < 9 || config[0] != 9 || config[1] != 2 ||
        little16(config+2) != n || !config[4] || !config[5]) return false;
    bool candidate = false, hasHid = false, found = false;
    uint8_t number = 0, protocol = 0;
    BootInput first{};
    for (size_t pos=9; pos<n;) {
        if (n-pos < 2 || config[pos] < 2 || config[pos] > n-pos) return false;
        const auto *d=config+pos;
        pos += d[0];
        if (d[1] == 4) {
            if (d[0] != 9) return false;
            number=d[2]; protocol=d[7]; hasHid=false;
            candidate=(!wanted || protocol==wanted) && d[3]==0 && d[4]!=0 && d[5]==3 && d[6]==1 &&
                      (protocol==BootInput::Keyboard || protocol==BootInput::Mouse);
        } else if (d[1] == 0x21 && candidate) {
            // USB HID descriptor: at least one full subordinate descriptor and
            // a real Report descriptor, not just a class byte from the interface.
            if (d[0] < 9 || d[0] != 6 + 3*d[5]) return false;
            const unsigned version = little16(d+2);
            if (version < 0x0100 || version >= 0x0200) {candidate=false;continue;}
            for (unsigned j=0; j<d[5]; ++j)
                if (d[6+j*3]==0x22 && little16(d+7+j*3)>0) hasHid=true;
        } else if (d[1] == 5 && candidate && hasHid) {
            if (d[0] < 7) return false;
            const unsigned bytes = little16(d+4);
            if (!(d[2]&0x80) || (d[2]&0x70) || !(d[2]&0xf) || (d[3]&3)!=3 ||
                !d[6] || bytes>64 || bytes<(protocol==BootInput::Keyboard?8u:3u)) continue;
            if (!found) {
                first = {config[5],number,d[2],d[6],protocol,uint16_t(bytes)};
                found=true;
            }
        }
    }
    if (!found) return false;
    out=first;
    return true;
}

}
