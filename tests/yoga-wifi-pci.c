/* SPDX-License-Identifier: MIT */
/* Real nw_abi.h and nw_pci.c, minimal host stand-ins for Linux types.
 * Every callback runs against a 256-byte RAM fixture, never an endpoint. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "YogaWifiPci.h"
#include "nw_abi.h"

typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t phys_addr_t;
struct atomic_notifier_head { int dummy; };
struct pci_bus { int number; };
struct pci_device_id { u32 vendor, device; };
struct pci_dev {
    struct { const char *name; uint64_t dma_mask; } dev;
    struct pci_bus *bus;
    u16 vendor, device, subsystem_vendor, subsystem_device, msi_cap;
    int nvec, msi_enabled, irq;
};
struct pci_driver {
    const struct pci_device_id *id_table;
    int (*probe)(struct pci_dev *, const struct pci_device_id *);
    void (*remove)(struct pci_dev *);
};
struct msi_desc {
    struct { u32 address_lo, address_hi, data; } msg;
    struct { struct { unsigned is_64; } msi_attrib; } pci;
};
#define device_initialize(d) ((void)(d))
#define lx_log(...) ((void)0)
#if defined(_WIN64) && defined(__clang__)
/* The upstream fallback in lx_ioremap assumes LP64. Keep its Windows
 * warning visible. These PCI fixtures never map memory or use that path. */
#pragma clang diagnostic push
#pragma clang diagnostic warning "-Wint-to-void-pointer-cast"
#endif
#include "nw_pci.c"
#if defined(_WIN64) && defined(__clang__)
#pragma clang diagnostic pop
#endif

static uint8_t ram[256];
static struct yoga_wifi_pci info;
static unsigned writes, probes, reads;

static void put(unsigned off, unsigned width, uint32_t value)
{
    assert(off + width <= sizeof(ram));
    for (unsigned i = 0; i < width; ++i) ram[off + i] = (uint8_t)(value >> (i * 8));
}

static void endpoint(unsigned msi, unsigned pcie, int wide)
{
    memset(ram, 0, sizeof(ram));
    put(0, 4, 0x110717cb);
    put(6, 2, 0x10);
    put(8, 4, 0x02800001);
    put(0x2c, 4, 0xe0e917aa);
    ram[0x34] = 0x40;
    ram[0x40] = 1; ram[0x41] = (uint8_t)msi;
    ram[msi] = 5; ram[msi + 1] = (uint8_t)pcie;
    ram[msi + 2] = 10 | (wide ? 128 : 0);
    ram[pcie] = 0x10; ram[pcie + 2] = 2;
    put(pcie + 8, 2, 0x3042);
}

static int read_config(int off, int size, uint32_t *value)
{
    uint16_t pos;
    int rc = yoga_wifi_cfg_offset(&info, off, size, &pos);
    if (rc) return rc;
    *value = 0;
    for (int i = 0; i < size; ++i) *value |= (uint32_t)ram[pos + i] << (i * 8);
    ++reads;
    return 0;
}

static int write_config(int off, int size, uint32_t value)
{
    uint16_t pos;
    int rc = yoga_wifi_cfg_offset(&info, off, size, &pos);
    if (rc) return rc;
    assert((pos == info.pcie_cap + 8 && size == 2) ||
           (pos >= info.msi_cap && pos <= info.msi_cap + (info.msi_64 ? 12 : 8) && size == 4));
    put(pos, (unsigned)size, value);
    ++writes;
    return 0;
}

static int target(uint32_t *lo, uint32_t *hi, uint32_t *data)
{
    *lo = 0x1000; *hi = info.msi_64 ? 1 : 0; *data = 64;
    return 0;
}

static int matched(struct pci_dev *dev, const struct pci_device_id *id)
{
    assert(dev->vendor == id->vendor && dev->device == id->device);
    assert(dev->subsystem_vendor == 0x17aa && dev->subsystem_device == 0xe0e9);
    assert(dev->msi_cap == info.msi_cap);
    ++probes;
    return 0;
}

static void gone(struct pci_dev *dev) { (void)dev; }

static void run(unsigned msi, unsigned pcie, int wide)
{
    endpoint(msi, pcie, wide);
    assert(!yoga_wifi_parse_pci(4, 0x100, ram, sizeof(ram), &info));
    assert(info.msi_cap == msi && info.pcie_cap == pcie);
    assert(info.msi_vectors == 32 && info.msi_64 == wide);
    struct nw_board board = {
        .device_id = info.device_id, .msi_cap = info.msi_cap,
        .cfg_read = read_config, .cfg_write = write_config, .msi_target = target
    };
    static const struct pci_device_id ids[] = {{0x17cb,0x1107}, {0,0}};
    struct pci_driver driver = {ids, matched, gone};
    nw_board = &board;
    writes = probes = reads = 0;
    assert(!pci_register_driver(&driver));
    assert(probes == 1 && writes == 1 && reads == 3);
    assert(ram[pcie + 8] == 0x42 && ram[pcie + 9] == EXPECT_MRRS_BYTE);
    assert(pci_alloc_irq_vectors(&g_dev, 16, 16, 0) == 16);
    assert(writes == (wide ? 5u : 4u) && reads == 4);
    assert(ram[msi + 5] == 0x10 && ram[msi + (wide ? 12 : 8)] == 64);
    assert(!wide || ram[msi + 8] == 1);
    pci_free_irq_vectors(&g_dev);
    pci_unregister_driver(&driver);
    nw_board = NULL;
}

static void refused(unsigned segment, unsigned rid, size_t length)
{
    memset(&info, 0xff, sizeof(info));
    assert(yoga_wifi_parse_pci(segment, rid, ram, length, &info) != YOGA_WIFI_OK);
    assert(!info.device_id && !info.msi_cap && !info.pcie_cap);
}

int main(void)
{
    run(0x50, 0x70, 0);
    run(0x90, 0x50, 1); /* Non-monotone list, relocated capabilities. */
    uint16_t pos;
    assert(!yoga_wifi_cfg_offset(&info, (int)0x80000008u, 2, &pos) && pos == 0x58);
    assert(!yoga_wifi_cfg_offset(&info, 0xfc, 4, &pos) && pos == 0xfc);
    assert(yoga_wifi_cfg_offset(&info, (int)0x80001008u, 2, &pos) && !pos);
    assert(yoga_wifi_cfg_offset(&info, (int)0x80000014u, 1, &pos));
    assert(yoga_wifi_cfg_offset(&info, -1, 1, &pos));
    assert(yoga_wifi_cfg_offset(&info, 0x100, 1, &pos));
    assert(yoga_wifi_cfg_offset(&info, 0x51, 2, &pos));
    assert(yoga_wifi_cfg_offset(&info, 0x50, 3, &pos));
    refused(6, 0x100, 256);
    refused(4, 0x101, 256);
    for (size_t n = 0; n < 256; ++n) refused(4, 0x100, n);
    const uint8_t bad[][2] = {
        {0,0}, {2,0}, {8,0}, {10,1}, {0x2c,0}, {0x2e,0}, {6,0}, {14,1},
        {0x34,0}, {0x41,0x20}, {0x41,0x40}, {0x41,0x51}, {0x41,0xfd},
        {0x51,0x54}, {0x51,0}, {0x52,12}, {0x70,5}, {0x72,0x42}, {0x71,0x50}
    };
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) {
        endpoint(0x50, 0x70, 0);
        ram[bad[i][0]] = bad[i][1];
        refused(4, 0x100, 256);
    }
    endpoint(0x50, 0x70, 0);
    ram[0x51] = 0xfc; ram[0xfc] = 0x10; ram[0xfe] = 2;
    refused(4, 0x100, 256);
    puts("PASS: real Ath12kWifi PCI glue, Yoga identity, MSI, MRRS, moved caps and negative cases");
}
