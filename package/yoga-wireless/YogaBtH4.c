// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "YogaBtH4.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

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
