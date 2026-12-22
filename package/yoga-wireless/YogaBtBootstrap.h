// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "YogaBtHost.h"
#include <errno.h>
#include <string.h>

static inline int yoga_bt_script(const char *id, const char *script)
{
    if (id && !strcmp(id, "RunBuiltinScript") && script) {
        if (!strcmp(script, "boot")) return BT_BOOT;
        if (!strcmp(script, "init")) return BT_INIT;
    }
    // No sleep/power-off or vendor command implementation on this UART.
    return BT_UNSUPPORTED;
}

static inline int yoga_bt_bootstrap(int which, struct yoga_bt_state *s,
                                    int (*query)(int, struct yoga_bt_state *),
                                    int (*registry)(struct yoga_bt_state *),
                                    void (*pause_retry)(void))
{
    for (unsigned i = 0; ; ++i) {
        memset(s, 0, sizeof(*s));
        int e = query(which, s);
        if (which != BT_BOOT && which != BT_INIT) return ENOTSUP;
        if (e == ENOENT || e == EPERM || e == EACCES) {
            // An absent or sandbox-inaccessible sysctl may still have a
            // published registry service. Never override a controller error.
            memset(s, 0, sizeof(*s));
            e = registry(s);
        }
        if (!e) e = (int)s->error;
        if (e != EAGAIN) {
            if (e) return e;
            if (!s->manufacturer || s->manufacturer > UINT16_MAX || !s->firmware[0])
                return EPROTO;
            for (size_t j = 0; j < sizeof(s->firmware); ++j) {
                unsigned char c = (unsigned char)s->firmware[j];
                if (!c) return 0;
                if (c < 32 || c > 126) return EPROTO;
            }
            return EPROTO;
        }
        if (i == 149) return ETIMEDOUT;
        pause_retry();
    }
}
