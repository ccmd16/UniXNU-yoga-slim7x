/* SPDX-License-Identifier: MIT */
#ifndef YOGA_WIFI_PCI_H
#define YOGA_WIFI_PCI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum yoga_wifi_result {
    YOGA_WIFI_OK = 0, YOGA_WIFI_BAD_INPUT = -1, YOGA_WIFI_WRONG_ENDPOINT = -2,
    YOGA_WIFI_INVALID_CAPS = -3, YOGA_WIFI_UNSUPPORTED = -4,
    YOGA_WIFI_BAD_OFFSET = -5
};

struct yoga_wifi_pci {
    uint16_t device_id;
    uint8_t msi_cap, pcie_cap;
    uint8_t msi_vectors, msi_64;
};

/* Only a provider's ordinary memory snapshot is valid here. This does not
 * allocate the BAR, enable bus mastering or establish resource ownership. */
int yoga_wifi_parse_pci(unsigned segment, unsigned requester,
                        const uint8_t *snapshot, size_t length,
                        struct yoga_wifi_pci *out);

/* Translate nw_board.cfg_read/cfg_write offsets. This is bounds validation,
 * not permission to access the result. A provider must separately authorize
 * register, direction and value, and serialize access against teardown. */
int yoga_wifi_cfg_offset(const struct yoga_wifi_pci *pci, int encoded, int width,
                         uint16_t *offset);

#ifdef __cplusplus
}
#endif
#endif
