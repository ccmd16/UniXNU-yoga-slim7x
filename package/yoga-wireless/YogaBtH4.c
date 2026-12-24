// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "YogaBtH4.h"
#include "YogaBtHost.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

// Cumulative observations only. The log sampler must never take the TTY lock.
static uint32_t host[8];
static void save(unsigned i, uint32_t value)
{
    __atomic_store_n(&host[i], value, __ATOMIC_RELAXED);
}
void yoga_bt_host(uint32_t *out)
{
    for (unsigned i = 0; i < 8; ++i)
        out[i] = __atomic_load_n(&host[i], __ATOMIC_RELAXED);
}
void yoga_bt_mark(unsigned bit)
{
    __atomic_fetch_or(&host[0], 1u << bit, __ATOMIC_RELAXED);
}
void yoga_bt_error(unsigned stage, int error, uint32_t ioctl)
{
    if (!error) return;
    if (ioctl) save(2, ioctl);
    save(1, (stage << 16) | (uint16_t)error);
}
static void progress(unsigned bit)
{
    __atomic_fetch_or(&host[6], 1u << bit, __ATOMIC_RELAXED);
}
void yoga_bt_observe(uint32_t flags)
{
    __atomic_fetch_or(&host[6], flags & ~0x3ffu, __ATOMIC_RELAXED);
}
static unsigned le16(const uint8_t *p)
{
    return p[0] | p[1] << 8;
}

// Called only for complete, accepted frames. Never sample ACL, audio, addresses,
// passkeys or key data. A locally rejected vendor command is not a radio event.
void yoga_bt_frame(const uint8_t *p, size_t n, int local)
{
    if (!n) return;
    if (local) {
        if (n == 7 && p[0] == 4 && p[1] == 14) {
            yoga_bt_mark(14);
            save(7, le16(p+4));
        }
        return;
    }
    if (p[0] == 1 && n >= 4) {
        unsigned op = le16(p+1);
        yoga_bt_mark(12);
        save(3, op);
        if (op == 0x0401 && n == 9) progress(0); // Inquiry
        if (((op == 0x200c && n == 6) || (op == 0x2042 && n == 10)) && p[4] == 1)
            progress(1); // LE (Extended) Set Scan Enable
        if ((op == 0x0405 && n == 17) || (op == 0x200d && n == 29) ||
            (op == 0x2043 && n >= 30)) progress(4);
        return;
    }
    if (p[0] != 4 || n < 4) return;
    yoga_bt_mark(13);
    unsigned event = p[1], status = p[3], op = 0;
    switch (event) {
    case 0x0e: // Command Complete
        if (n < 7) return;
        op = le16(p+4);
        status = p[6];
        break;
    case 0x0f: // Command Status
        if (n != 7) return;
        op = le16(p+5);
        break;
    case 0x02: case 0x22: case 0x2f:
        if (n >= (event == 0x2f ? 258u : 18u) && p[3]) progress(2);
        return;
    case 0x3e: // LE Meta
        if (n < 5) return;
        if (p[3] == 2 || p[3] == 0x0d) {
            if (n >= (p[3] == 2 ? 15u : 29u) && p[4]) progress(3);
            return;
        }
        if (!((p[3] == 1 && n == 22) || (p[3] == 10 && n == 34))) return;
        status = p[4];
        op = p[3];
        if (!status) progress(5);
        break;
    case 3: if (n == 14 && !status) progress(5); break; // Connection Complete
    case 6: if (n == 6 && !status) progress(7); break; // Authentication Complete
    case 8: case 0x59:
        if (n == (event == 8 ? 7u : 8u) && !status && p[6]) progress(8);
        break;
    case 0x16: case 0x31: case 0x33: case 0x34:
        if (n == (event == 0x33 ? 13u : 9u)) progress(6);
        return;
    case 0x36: if (n == 10 && !status) progress(9); break; // Simple Pairing Complete
    case 0x01: case 0x10: break; // Inquiry Complete or Hardware Error
    default: return;
    }
    uint32_t result = (event << 24) | (status << 16) | op;
    if (event == 14 || event == 15) save(4, result);
    if (status) save(5, result);
}

int yoga_h4_feed(struct yoga_h4 *p, bool tx, const uint8_t *data, size_t n,
                 yoga_h4_emit emit, void *context)
{
    static const uint8_t header[] = {0, 4, 5, 4, 3, 5};
    while (n--) {
        const uint8_t b = *data++;
        if (!p->used) {
            // Optional IBS tokens may occur only at a packet boundary.
            if (!tx && b >= 0xfc && b <= 0xfe) {
                if (b == 0xfd) {
                    const uint8_t ack = 0xfc;
                    int error = emit(context, true, &ack, 1);
                    if (error) return error;
                }
                continue;
            }
            if (!b || b > 5 || b == (tx ? 4 : 1)) return -EILSEQ;
            p->target = header[b];
        }
        p->bytes[p->used++] = b;
        const uint8_t type = p->bytes[0];
        if (p->used == header[type]) {
            if (type == 2 || type == 5) {
                unsigned length = p->bytes[3] | (b << 8);
                if (type == 5) length &= 0x3fff;
                p->target += length;
            } else p->target += b;
            if (p->target > sizeof(p->bytes)) {
                p->used = 0;
                return -EMSGSIZE;
            }
        }
        if (p->used == p->target) {
            p->used = 0;
            // Vendor commands are controller-specific. In particular host
            // traffic must not re-enter QCA EDL, retune UART or change BD_ADDR.
            if (type == 1 && (p->bytes[2] & 0xfc) == 0xfc) {
                const uint8_t unsupported[] = {4, 0x0e, 4, 1, p->bytes[1], p->bytes[2], 1};
                int error = emit(context, false, unsupported, sizeof(unsupported));
                if (error) return error;
                continue;
            }
            int error = emit(context, tx, p->bytes, p->target);
            if (error) return error;
        }
    }
    return 0;
}
