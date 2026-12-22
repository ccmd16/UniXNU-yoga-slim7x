// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from sqlsec/Snapdragon-Hackintosh c0d3d98. See NOTICE.bluetooth.
// X1EQcaBt: Clean-room H4 transport + WCN7850 QCA bootloader/firmware download + HCI verification.

#include "X1EQcaBt.h"
#include <string.h>

#ifdef KERNEL
#include <libkern/libkern.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdio.h>
#endif

// H4 packet indicators
#define H4_CMD_PKT      0x01u
#define H4_ACL_PKT      0x02u
#define H4_SCO_PKT      0x03u
#define H4_EVT_PKT      0x04u
#define H4_IBS_SLEEP    0xFCu
#define H4_IBS_WAKE     0xFDu
#define H4_IBS_WACK     0xFEu

// HCI opcodes & events
#define HCI_OP_RESET                0x0C03u
#define HCI_OP_SET_EVENT_MASK       0x0C01u
#define HCI_OP_READ_LOCAL_VERSION   0x1001u
#define HCI_OP_READ_LOCAL_FEATURES  0x1003u
#define HCI_OP_READ_BD_ADDR         0x1009u
#define HCI_OP_LE_SET_EVENT_MASK    0x2001u
#define HCI_OP_LE_SET_SCAN_PARAM    0x200Bu
#define HCI_OP_LE_SET_SCAN_ENABLE   0x200Cu

#define HCI_EV_CMD_COMPLETE         0x0Eu
#define HCI_EV_CMD_STATUS           0x0Fu
#define HCI_EV_HW_ERROR             0x10u
#define HCI_EV_LE_META              0x3Eu
#define HCI_EV_VENDOR               0xFFu

#define HCI_LE_SUBEV_ADV_REPORT     0x02u
#define HCI_LE_SUBEV_EXT_ADV_REPORT 0x0Du

// QCA vendor opcodes & EDL sub-opcodes
#define QCA_OP_EDL_PATCH            0xFC00u
#define QCA_OP_DISABLE_LOG          0xFC17u
#define QCA_OP_SET_BDADDR           0xFC14u
#define QCA_OP_SET_BAUD             0xFC48u

#define QCA_EDL_VER_REQ             0x19u
#define QCA_EDL_TLV_REQ             0x1Eu
#define QCA_EDL_BUILD_INFO_REQ      0x20u
#define QCA_EDL_BID_REQ             0x23u
#define QCA_TLV_MAX_SEG             243u

static inline uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t qca_baud_code(uint32_t baud)
{
    switch (baud) {
    case 115200:  return 0x00u;
    case 921600:  return 0x0Au;
    case 1000000: return 0x0Bu;
    case 2000000: return 0x0Du;
    case 3000000: return 0x0Eu;
    case 3200000: return 0x11u;
    default:      return 0x00u;
    }
}

static int read_exact(const struct x1e_qca_bt_ops *ops, uint8_t *buf, size_t n, uint64_t deadline_ms)
{
    size_t got = 0;
    while (got < n) {
        uint64_t now = ops->now_ms(ops->ctx);
        if (now >= deadline_ms)
            return -ETIMEDOUT;
        uint32_t rem = (uint32_t)(deadline_ms - now);
        size_t r = ops->uart_read(ops->ctx, buf + got, n - got, rem > 50u ? 50u : rem);
        got += r;
    }
    return 0;
}

static int recv_h4_event(const struct x1e_qca_bt_ops *ops, struct x1e_qca_bt_info *info,
                         uint8_t *evt_code, uint8_t *payload, size_t max_payload,
                         size_t *out_len, uint32_t timeout_ms)
{
    const uint64_t deadline = ops->now_ms(ops->ctx) + timeout_ms;
    for (;;) {
        uint8_t pkt_type = 0;
        int e = read_exact(ops, &pkt_type, 1, deadline);
        if (e)
            return e;


        if (pkt_type == H4_IBS_SLEEP || pkt_type == H4_IBS_WAKE || pkt_type == H4_IBS_WACK) {
            info->ibs_bytes_skipped++;
            continue;
        }
        if (pkt_type == H4_ACL_PKT) {
            uint8_t hdr[4];
            e = read_exact(ops, hdr, 4, deadline);
            if (e) return e;
            uint16_t dlen = get_le16(hdr + 2);
            uint8_t scratch[64];
            while (dlen > 0) {
                size_t chunk = dlen > sizeof(scratch) ? sizeof(scratch) : dlen;
                e = read_exact(ops, scratch, chunk, deadline);
                if (e) return e;
                dlen -= (uint16_t)chunk;
            }
            continue;
        }
        if (pkt_type == H4_SCO_PKT) {
            uint8_t hdr[3];
            e = read_exact(ops, hdr, 3, deadline);
            if (e) return e;
            uint8_t dlen = hdr[2];
            uint8_t scratch[64];
            while (dlen > 0) {
                size_t chunk = dlen > sizeof(scratch) ? sizeof(scratch) : dlen;
                e = read_exact(ops, scratch, chunk, deadline);
                if (e) return e;
                dlen -= (uint8_t)chunk;
            }
            continue;
        }
        if (pkt_type != H4_EVT_PKT)
            continue; // resync on unexpected framing byte

        uint8_t hdr[2];
        e = read_exact(ops, hdr, 2, deadline);
        if (e)
            return e;
        *evt_code = hdr[0];
        const size_t plen = hdr[1];
        if (plen > max_payload)
            return -EMSGSIZE;
        if (plen > 0) {
            e = read_exact(ops, payload, plen, deadline);
            if (e)
                return e;
        }
        *out_len = plen;
        if (*evt_code == HCI_EV_HW_ERROR && plen >= 1) {
            info->hw_errors++;
            if (ops->log)
                ops->log(ops->ctx, "bt: controller HW_ERROR 0x%02x\n", payload[0]);
            return -EIO;
        }
        return 0;
    }
}

static int send_hci_cmd(const struct x1e_qca_bt_ops *ops, uint16_t opcode,
                        const uint8_t *params, uint8_t plen, uint32_t timeout_ms)
{
    uint8_t buf[260];
    if (plen && !params)
        return -EINVAL;
    buf[0] = H4_CMD_PKT;
    buf[1] = (uint8_t)(opcode & 0xFFu);
    buf[2] = (uint8_t)((opcode >> 8) & 0xFFu);
    buf[3] = plen;
    if (plen && params)
        memcpy(buf + 4, params, plen);
    return ops->uart_write(ops->ctx, buf, 4u + plen, timeout_ms);
}

static int hci_cmd_sync(const struct x1e_qca_bt_ops *ops, struct x1e_qca_bt_info *info,
                        uint16_t opcode, const uint8_t *params, uint8_t plen,
                        uint8_t *cc_payload, size_t max_cc, size_t *cc_len, uint32_t timeout_ms)
{
    int e = send_hci_cmd(ops, opcode, params, plen, timeout_ms);
    if (e)
        return e;

    const uint64_t deadline = ops->now_ms(ops->ctx) + timeout_ms;
    for (;;) {
        uint64_t now = ops->now_ms(ops->ctx);
        if (now >= deadline)
            return -ETIMEDOUT;
        uint8_t evt = 0;
        size_t len = 0;
        e = recv_h4_event(ops, info, &evt, cc_payload, max_cc, &len, (uint32_t)(deadline - now));
        if (e)
            return e;
        if (evt == HCI_EV_CMD_COMPLETE && len >= 3u) {
            uint16_t rx_op = get_le16(cc_payload + 1);
            if (rx_op == opcode) {
                *cc_len = len;
                return 0;
            }
        } else if (evt == HCI_EV_CMD_STATUS && len >= 4u) {
            uint16_t rx_op = get_le16(cc_payload + 2);
            if (rx_op == opcode && cc_payload[0] != 0)
                return -EIO;
        }
    }
}

static int qca_send_tlv_image(const struct x1e_qca_bt_ops *ops, struct x1e_qca_bt_info *info,
                              const uint8_t *data, size_t size, uint8_t dnld_mode,
                              uint32_t *seg_count_out)
{
    size_t off = 0;
    uint32_t segs = 0;
    uint8_t cc[260];
    size_t cc_len = 0;

    while (off < size) {
        size_t remain = size - off;
        uint8_t seg_len = (remain > QCA_TLV_MAX_SEG) ? (uint8_t)QCA_TLV_MAX_SEG : (uint8_t)remain;
        const bool is_last = (remain == seg_len) || (seg_len < QCA_TLV_MAX_SEG);

        uint8_t cmd[2 + QCA_TLV_MAX_SEG];
        cmd[0] = QCA_EDL_TLV_REQ;
        cmd[1] = seg_len;
        memcpy(cmd + 2, data + off, seg_len);

        int e;
        if (!is_last && (dnld_mode == 1u || dnld_mode == 2u || dnld_mode == 3u)) {
            e = send_hci_cmd(ops, QCA_OP_EDL_PATCH, cmd, (uint8_t)(2u + seg_len), 1000);
        } else {

            e = hci_cmd_sync(ops, info, QCA_OP_EDL_PATCH, cmd, (uint8_t)(2u + seg_len),
                             cc, sizeof(cc), &cc_len, 2000);
            if (e || cc_len < 5u || cc[3] != 0x00u || cc[4] != QCA_EDL_TLV_REQ) {
                if (ops->log) {
                    ops->log(ops->ctx, "bt: tlv seg=%u fail e=%d cc_len=%zu st=%#x rt=%#x\n",
                             segs, e, cc_len, cc_len > 3 ? cc[3] : 0xff, cc_len > 4 ? cc[4] : 0xff);
                }

                if (!e) e = -EIO;
            }
        }
        if (e)
            return e;

        off += seg_len;
        segs++;
    }
    if (seg_count_out)
        *seg_count_out = segs;
    return 0;
}

static int patch_nvm_tags(uint8_t *nvm, size_t size, uint8_t baud_code)
{
    if (size < 4u)
        return -EINVAL;
    uint32_t type_len = get_le32(nvm);
    uint32_t tlv_type = type_len & 0xFFu;
    uint32_t length = type_len >> 8;
    size_t base = 4u;

    if (tlv_type == 4u) {
        if (size < 8u)
            return -EINVAL;
        type_len = get_le32(nvm + 4u);
        tlv_type = type_len & 0xFFu;
        length = type_len >> 8;
        base = 8u;
    }
    if (tlv_type != 2u || base + length > size)
        return -EINVAL;

    bool rate = false, sleep = false;
    size_t idx = 0;
    while (idx + 12u <= length) {
        uint8_t *tag = nvm + base + idx;
        uint16_t tag_id = get_le16(tag);
        uint16_t tag_len = get_le16(tag + 2u);
        if (idx + 12u + tag_len > length)
            return -EINVAL;
        uint8_t *val = tag + 12u;
        if (tag_id == 17u && tag_len >= 3u) {
            // Disable software IBS (bit 7 = 0) and set operating baud code
            val[0] &= (uint8_t)~0x80u;
            val[1] = baud_code;
            rate = true;
        } else if (tag_id == 27u && tag_len >= 1u) {
            // Disable deep sleep (bit 0 = 0)
            val[0] &= (uint8_t)~0x01u;
            sleep = true;
        }
        idx += 12u + tag_len;
    }
    return (rate && sleep && idx == length) ? 0 : -EINVAL;
}

int x1e_qca_bt_boot(const struct x1e_qca_bt_ops *ops, uint32_t target_baud,
                    const uint8_t bdaddr[6],
                    struct x1e_qca_bt_info *info)
{
    if (!ops || !ops->uart_write || !ops->uart_read || !ops->uart_set_baud ||
        !ops->uart_set_flow || !ops->delay_ms || !ops->now_ms || !ops->get_fw ||
        !ops->alloc || !ops->free_mem || !info)
        return -EINVAL;

    memset(info, 0, sizeof(*info));
    uint8_t cc[260];
    size_t cc_len = 0;

    // 1. Read EDL SoC version at 115200 baud

    uint8_t cmd_ver = QCA_EDL_VER_REQ;
    int e = hci_cmd_sync(ops, info, QCA_OP_EDL_PATCH, &cmd_ver, 1, cc, sizeof(cc), &cc_len, 1500);
    if (e) {
        if (ops->log) ops->log(ops->ctx, "bt: EDL version req failed: %d\n", e);

        return e;
    }
    if (cc_len < 17u || cc[3] != 0x00u || cc[4] != QCA_EDL_VER_REQ) {
        if (ops->log) ops->log(ops->ctx, "bt: EDL version bad reply len=%zu st=%u rt=%#x\n",
                               cc_len, cc_len > 3 ? cc[3] : 0xff, cc_len > 4 ? cc[4] : 0xff);

        return -EILSEQ;
    }
    const size_t ver_off = (cc_len >= 18u) ? 6u : 5u;
    info->product_id = get_le32(cc + ver_off + 0u);
    info->patch_ver  = get_le16(cc + ver_off + 4u);
    info->rom_ver    = get_le16(cc + ver_off + 6u);
    info->soc_id     = get_le32(cc + ver_off + 8u);
    if (ops->log) {
        ops->log(ops->ctx, "bt: EDL prod=%#x soc=%#x rom=%#x patch=%#x\n",
                 info->product_id, info->soc_id, info->rom_ver, info->patch_ver);
    }

    if (!info->soc_id || info->rom_ver != 0x0200u || target_baud != 3200000u)
        return -ENXIO;
    // 2. Switch operating baud rate (default 3.2 Mbaud)
    const uint8_t baud_code = qca_baud_code(target_baud);
    if (target_baud != 115200u && baud_code != 0u) {
        ops->uart_set_flow(ops->ctx, false);
        e = send_hci_cmd(ops, QCA_OP_SET_BAUD, &baud_code, 1, 500);
        if (e) {
            ops->uart_set_flow(ops->ctx, true);
            return e;
        }
        ops->delay_ms(ops->ctx, 1);
        e = ops->uart_set_baud(ops->ctx, target_baud);

        ops->uart_set_flow(ops->ctx, true);
        if (e) {
            if (ops->log) ops->log(ops->ctx, "bt: host set_baud(%u) failed: %d\n", target_baud, e);
            return e;
        }
        // Wait for controller's 0xFC48 Command Complete (or VSE 0x92) at the new baud rate
        const uint64_t sr_deadline = ops->now_ms(ops->ctx) + 150u;
        bool sr_ok = false;
        while (ops->now_ms(ops->ctx) < sr_deadline) {
            uint64_t now = ops->now_ms(ops->ctx);
            uint32_t rem = (now < sr_deadline) ? (uint32_t)(sr_deadline - now) : 1u;
            uint8_t evt = 0;
            size_t len = 0;
            e = recv_h4_event(ops, info, &evt, cc, sizeof(cc), &len, rem);
            if (e && e != -ETIMEDOUT) return e;
            if (e)
                break;
            if (evt == HCI_EV_CMD_COMPLETE && len >= 3u && get_le16(cc + 1) == QCA_OP_SET_BAUD) {
                sr_ok = len >= 4u && cc[3] == 0u;
                if (ops->log) ops->log(ops->ctx, "bt: speed_reply cc (len=%zu st=%#x)\n", len, len > 3u ? cc[3] : 0u);
                break;
            }
            if (evt == HCI_EV_VENDOR && len >= 1u && cc[0] == 0x92u) {
                sr_ok = true;
                if (ops->log) ops->log(ops->ctx, "bt: speed_reply vse ok (len=%zu)\n", len);
                break;
            }
            if (ops->log)
                ops->log(ops->ctx, "bt: speed_wait skip evt=%#x len=%zu\n", evt, len);
        }
        if (!sr_ok) {
            e = hci_cmd_sync(ops, info, QCA_OP_EDL_PATCH, &cmd_ver, 1,
                             cc, sizeof(cc), &cc_len, 500);
            if (e || cc_len < 17u || cc[3] || cc[4] != QCA_EDL_VER_REQ ||
                get_le32(cc + (cc_len >= 18u ? 6u : 5u)) != info->product_id)
                return e ? e : -EIO;

        }
        ops->delay_ms(ops->ctx, 10);
        if (ops->log) ops->log(ops->ctx, "bt: switched UART to %u baud (code %#x)\n", target_baud, baud_code);
    }

    // 3. Download rampatch (hmtbtfw20.tlv)
    const uint8_t *fw_data = NULL;
    size_t fw_size = 0;
    e = ops->get_fw(ops->ctx, "hmtbtfw20.tlv", &fw_data, &fw_size);
    if (e || !fw_data || fw_size < 32u || fw_data[0] != 1u ||
        (get_le32(fw_data) >> 8) != fw_size - 4u || get_le16(fw_data+18) != info->rom_ver) {
        if (ops->log) ops->log(ops->ctx, "bt: missing/invalid hmtbtfw20.tlv (e=%d sz=%zu)\n", e, fw_size);
        return e ? e : -ENOENT;
    }
    const uint8_t dnld_mode = fw_data[14];
    e = qca_send_tlv_image(ops, info, fw_data, fw_size, dnld_mode, &info->rampatch_segs);
    if (e) {
        if (ops->log) ops->log(ops->ctx, "bt: rampatch download failed: %d\n", e);
        return e;
    }
    if (ops->log) ops->log(ops->ctx, "bt: rampatch downloaded (%u segs, %zu B)\n", info->rampatch_segs, fw_size);

    ops->delay_ms(ops->ctx, 10);

    // Require the board-specific calibration before programming NVM.
    uint8_t cmd_bid = QCA_EDL_BID_REQ;
    e = hci_cmd_sync(ops, info, QCA_OP_EDL_PATCH, &cmd_bid, 1, cc, sizeof(cc), &cc_len, 1500);
    if (e || cc_len < 8u || cc[3] || cc[4] != QCA_EDL_BID_REQ)
        return e ? e : -EIO;
    info->board_id = (uint16_t)(((uint16_t)cc[6] << 8) | cc[7]);
    if (info->board_id != 0x112u) return -ENXIO;
    memcpy(info->nvm_name, "hmtnv20.b112", sizeof("hmtnv20.b112"));
    const uint8_t *nvm_ro = NULL;
    size_t nvm_size = 0;
    e = ops->get_fw(ops->ctx, info->nvm_name, &nvm_ro, &nvm_size);
    if (e || !nvm_ro || nvm_size < 16u) {
        if (ops->log) ops->log(ops->ctx, "bt: missing NVM %s (e=%d)\n", info->nvm_name, e);
        return e ? e : -ENOENT;
    }

    uint8_t *nvm_rw = (uint8_t *)ops->alloc(ops->ctx, nvm_size);
    if (!nvm_rw)
        return -ENOMEM;
    memcpy(nvm_rw, nvm_ro, nvm_size);
    e = patch_nvm_tags(nvm_rw, nvm_size, baud_code);
    if (!e)
        e = qca_send_tlv_image(ops, info, nvm_rw, nvm_size, 0u, &info->nvm_segs);
    ops->free_mem(ops->ctx, nvm_rw, nvm_size);
    if (e) {
        if (ops->log) ops->log(ops->ctx, "bt: NVM %s download failed: %d\n", info->nvm_name, e);
        return e;
    }
    if (ops->log) ops->log(ops->ctx, "bt: NVM %s downloaded (bid=%#x, %u segs)\n",
                           info->nvm_name, info->board_id, info->nvm_segs);

    // 5. Disable SoC logging (best effort) + HCI_Reset
    const uint8_t log_off[2] = {0x14u, 0x00u};
    (void)hci_cmd_sync(ops, info, QCA_OP_DISABLE_LOG, log_off, 2, cc, sizeof(cc), &cc_len, 1000);

    e = hci_cmd_sync(ops, info, HCI_OP_RESET, NULL, 0, cc, sizeof(cc), &cc_len, 2000);
    if (e || cc_len < 4u || cc[3] != 0x00u) {
        if (ops->log) ops->log(ops->ctx, "bt: HCI_Reset failed: %d\n", e);
        return e ? e : -EIO;
    }

    // 6. Read FW Build Info
    uint8_t cmd_binfo = QCA_EDL_BUILD_INFO_REQ;
    if (hci_cmd_sync(ops, info, QCA_OP_EDL_PATCH, &cmd_binfo, 1, cc, sizeof(cc), &cc_len, 1000) == 0 &&
        cc_len >= 6u && cc[3] == 0x00u && cc[4] == QCA_EDL_BUILD_INFO_REQ) {
        size_t blen = cc[5];
        if (6u + blen > cc_len)
            blen = cc_len - 6u;
        if (blen >= sizeof(info->build_info))
            blen = sizeof(info->build_info) - 1u;
        memcpy(info->build_info, cc + 6u, blen);
        info->build_info[blen] = '\0';
        if (ops->log) ops->log(ops->ctx, "bt: FW build: %s\n", info->build_info);
    }

    // 7. Set public BD_ADDR (if provided) & verify via HCI_Read_BD_ADDR
    // /chosen/mac-address-bluetooth0 is MSB-first (e.g. 02:xx:xx:xx:00:03), which QCA 0xFC14
    // expects directly so HCI_Read_BD_ADDR returns standard little-endian {03,00,xx,xx,xx,02}.
    if (bdaddr) {
        uint8_t set_addr[6];
        memcpy(set_addr, bdaddr, 6u);
        e = hci_cmd_sync(ops, info, QCA_OP_SET_BDADDR, set_addr, 6, cc, sizeof(cc), &cc_len, 1000);
        if (e || cc_len < 4u || cc[3]) return e ? e : -EIO;
    }
    e = hci_cmd_sync(ops, info, HCI_OP_READ_BD_ADDR, NULL, 0, cc, sizeof(cc), &cc_len, 1000);
    if (e || cc_len < 10u || cc[3] != 0x00u)
        return e ? e : -EIO;
    memcpy(info->bdaddr, cc + 4u, 6u);

    for (unsigned i=0; bdaddr && i<6; ++i)
        if (info->bdaddr[5-i] != bdaddr[i]) return -EIO;

    // 8. Read Local Version & Features
    e = hci_cmd_sync(ops, info, HCI_OP_READ_LOCAL_VERSION, NULL, 0, cc, sizeof(cc), &cc_len, 1000);
    if (e || cc_len < 12u || cc[3] != 0x00u)
        return e ? e : -EIO;
    info->hci_version    = cc[4];
    info->hci_revision   = get_le16(cc + 5u);
    info->lmp_version    = cc[7];
    info->manufacturer   = get_le16(cc + 8u);
    info->lmp_subversion = get_le16(cc + 10u);

    if (hci_cmd_sync(ops, info, HCI_OP_READ_LOCAL_FEATURES, NULL, 0, cc, sizeof(cc), &cc_len, 1000) == 0 &&
        cc_len >= 12u && cc[3] == 0x00u) {
        memcpy(info->features, cc + 4u, 8u);
    }

    return 0;
}
