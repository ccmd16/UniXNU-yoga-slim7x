/* SPDX-License-Identifier: MIT */
#include "YogaWifiPci.h"

enum { CFG_BYTES = 256, FIRST_CAP = 0x40, PCIE_PREFIX = 0x14 };

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* Validate the conventional capability list before exposing either offset.
 * All consumed ranges occupy whole DWORDs. Unknown capabilities only claim
 * their header, so a header cannot overlap an MSI or PCIe field we use. */
int yoga_wifi_parse_pci(unsigned segment, unsigned requester,
                        const uint8_t *snapshot, size_t length,
                        struct yoga_wifi_pci *out)
{
    struct yoga_wifi_pci p = {0};
    uint64_t occupied = 0;
    if (!out) return YOGA_WIFI_BAD_INPUT;
    *out = p;
    if (!snapshot || length < CFG_BYTES) return YOGA_WIFI_BAD_INPUT;
    if (segment != 4 || requester != 0x100 ||
        le16(snapshot) != 0x17cb || le16(snapshot + 2) != 0x1107 ||
        le16(snapshot + 0x2c) != 0x17aa || le16(snapshot + 0x2e) != 0xe0e9 ||
        snapshot[8] != 1 || snapshot[9] != 0 || le16(snapshot + 10) != 0x0280 ||
        (snapshot[0x0e] & 0x7f) != 0)
        return YOGA_WIFI_WRONG_ENDPOINT;
    if (!(snapshot[6] & 0x10)) return YOGA_WIFI_INVALID_CAPS;
    for (unsigned off = snapshot[0x34]; off; off = snapshot[off + 1]) {
        if (off < FIRST_CAP || (off & 3)) return YOGA_WIFI_INVALID_CAPS;
        const uint16_t flags = le16(snapshot + off + 2);
        unsigned bytes = 4;
        switch (snapshot[off]) {
        case 0x05: { /* MSI */
            if (p.msi_cap) return YOGA_WIFI_INVALID_CAPS;
            const unsigned mmc = (flags >> 1) & 7;
            if (mmc > 5 || ((flags >> 4) & 7) > mmc)
                return YOGA_WIFI_INVALID_CAPS;
            p.msi_cap = (uint8_t)off;
            p.msi_vectors = (uint8_t)(1u << mmc);
            p.msi_64 = (flags >> 7) & 1;
            bytes = (p.msi_64 ? 16u : 12u) + ((flags & 0x100) ? 8u : 0u);
            break;
        }
        case 0x10: /* PCI Express endpoint, up to Link Status inclusive */
            if (p.pcie_cap) return YOGA_WIFI_INVALID_CAPS;
            if ((flags & 0xf0) || (flags & 15) != 2)
                return YOGA_WIFI_UNSUPPORTED;
            p.pcie_cap = (uint8_t)off;
            bytes = PCIE_PREFIX;
            break;
        }
        if (bytes > CFG_BYTES - off) return YOGA_WIFI_INVALID_CAPS;
        const uint64_t mask = ((UINT64_C(1) << (bytes / 4)) - 1) << (off / 4);
        if (occupied & mask) return YOGA_WIFI_INVALID_CAPS;
        occupied |= mask;
    }
    if (!p.msi_cap || !p.pcie_cap) return YOGA_WIFI_INVALID_CAPS;
    p.device_id = le16(snapshot + 2);
    *out = p;
    return YOGA_WIFI_OK;
}

int yoga_wifi_cfg_offset(const struct yoga_wifi_pci *pci, int encoded, int width,
                         uint16_t *offset)
{
    if (!offset) return YOGA_WIFI_BAD_INPUT;
    *offset = 0;
    if (!pci || pci->device_id != 0x1107 || pci->pcie_cap < FIRST_CAP ||
        pci->pcie_cap > CFG_BYTES - PCIE_PREFIX || (pci->pcie_cap & 3))
        return YOGA_WIFI_BAD_INPUT;
    if (width != 1 && width != 2 && width != 4) return YOGA_WIFI_BAD_OFFSET;
    /* nw_abi marks PCIe-relative offsets in bit 31. Do not strip other
     * high bits, otherwise a malformed request aliases a valid register. */
    const uint32_t raw = (uint32_t)encoded;
    const unsigned relative = raw >> 31;
    const unsigned pos = raw & 0x7fffffffu;
    const unsigned limit = relative ? PCIE_PREFIX : CFG_BYTES;
    if ((pos & (unsigned)(width - 1)) || pos > limit - (unsigned)width)
        return YOGA_WIFI_BAD_OFFSET;
    *offset = (uint16_t)(pos + (relative ? pci->pcie_cap : 0));
    return YOGA_WIFI_OK;
}
