/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Immutable facts supplied by the board provider; never a way to claim
 * access to arbitrary MMIO. The separate exclusive lease still owns I/O. */
struct scoped_geni_endpoint {
    uint8_t address;
    uint16_t hid_descriptor;
};
struct scoped_geni_hid_config {
    uint64_t controller_phys;
    uint32_t bus_hz,fw_revision,serial_timebase,retained_irq_mask,retained_scl;
    struct scoped_geni_endpoint key,relative;
};
static inline bool scoped_geni_endpoint_valid(struct scoped_geni_endpoint side) {
    return side.address>=8 && side.address<=0x77 && side.hid_descriptor;
}
static inline bool scoped_geni_hid_config_valid(const struct scoped_geni_hid_config *c) {
    if(!c || !c->controller_phys || (c->controller_phys&0xfffu) ||
       !(c->bus_hz==100000u || c->bus_hz==400000u) || !c->fw_revision || !c->serial_timebase ||
       !!c->retained_irq_mask!=!!c->retained_scl)
        return false;
    return scoped_geni_endpoint_valid(c->key) && scoped_geni_endpoint_valid(c->relative) &&
           c->key.address!=c->relative.address;
}
