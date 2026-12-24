// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stddef.h>

// Read-only bootstrap ABI. No controller address, device ID or packet payload.
struct yoga_bt_state {
    uint32_t error, manufacturer;
    char firmware[96];
    uint32_t tty_open, observations, listener_events;
};
// One source of truth for the read-only OIDs, their flags and the helper.
// The flags are observations only and never grant access or drive hardware.
#define YOGA_BT_QUERIES(X) \
    X(yoga_bt_state, BT_STATE, 1) \
    X(yoga_bt_boot, BT_BOOT, 2) \
    X(yoga_bt_init, BT_INIT, 3) \
    X(yoga_bt_unsupported, BT_UNSUPPORTED, 4) \
    X(yoga_bt_launcher, BT_LAUNCHER, 15) \
    X(yoga_bt_h4_ready, BT_H4_READY, 16) \
    X(yoga_bt_tool_kicked, BT_TOOL_KICKED, 17) \
    X(yoga_bt_tool_failed, BT_TOOL_FAILED, 18) \
    X(yoga_bt_listener, BT_LISTENER, 19) \
    X(yoga_bt_xpc_peer, BT_XPC_PEER, 20) \
    X(yoga_bt_daemon_kicked, BT_DAEMON_KICKED, 21) \
    X(yoga_bt_daemon_failed, BT_DAEMON_FAILED, 22) \
    X(yoga_bt_tty_present, BT_TTY_PRESENT, 23) \
    X(yoga_bt_released, BT_RELEASED, 24) \
    X(yoga_bt_release_error, BT_RELEASE_ERROR, 25) \
    X(yoga_bt_restored, BT_RESTORED, 26) \
    X(yoga_bt_restore_error, BT_RESTORE_ERROR, 27) \
    X(yoga_bt_listener_error, BT_LISTENER_ERROR, 28) \
    X(yoga_bt_listener_timeout, BT_LISTENER_TIMEOUT, 29) \
    X(yoga_bt_service_invalid, BT_SERVICE_INVALID, 30)
enum yoga_bt_query {
#define YOGA_BT_ENUM(name, id, bit) id = bit,
    YOGA_BT_QUERIES(YOGA_BT_ENUM)
#undef YOGA_BT_ENUM
};

// bt_host words 8..15 follow these launchctl steps. Each result is
// kind:16 + exit status, errno or signal:16. Zero means not attempted.
// Preserve historical step numbers. No board kickstart or rollback (5..7).
enum job_action { DisableStock, ReleaseStock, EnableBoard, BootstrapBoard, RestartHost, JobCount = 8,
                  ProbeStock = JobCount, ProbeBoard, ListenerEvent, PeerEvent, ReportCount };
// bt_xpc[0..1] are launchctl print results, separate from operational errors.
// [2..3] pack a saturated 16-bit count, seen mask and most recent event.
enum bt_xpc_event { ListenerCreateFailed = 1, ConnectionInvalid, ConnectionInterrupted,
                    TerminationImminent, OtherXpcError, UnexpectedObject };
enum job_result { JobExit = 1, JobErrno, JobSignal };
#define YOGA_BT_JOB_OID "kern.yoga_bt_launch_result"
// /var/diag shares the numeric write transport only. Never fold status
// into a launchctl result or an XPC event word.
#define YOGA_DIAG_STEP 64u

// bt_host[6] keeps the original HCI progress bits. The additional facts
// never publish identifiers or change controller, launchd or XPC policy.
// The registry snapshot comes from the kernel. Two 5-bit IOKit snapshots
// come from the resident, followed by the observed dictionary sender class.
#define YOGA_BT_OBSERVE_STEP 66u
enum {
    BtRegistryChecked = 1u << 10, BtChosenFound = 1u << 11, BtChosenAddress = 1u << 12,
    BtDtFound = 1u << 13, BtDtAddress = 1u << 14, BtDtEncoding = 1u << 15,
    BtDtSpeed = 1u << 16, BtServiceTransport = 1u << 17,
    BtBeforeShift = 18, BtAfterShift = 23, BtSenderShift = 28
};
enum {
    BtHciChecked = 1u, BtHciMatchOk = 2u, BtHciController = 4u,
    BtHciChildrenOk = 8u, BtHciClient = 16u
};
enum { BtDictionary = 1u, BtBluetoothd = 2u, BtOtherSender = 4u, BtUnknownSender = 8u };

// First eight words of the cumulative log ABI. Only protocol fields, never peer identity.
// 0: bits 0..5 sysctl registration, state/boot/init/unsupported reads, ready
//    boot/init read. 6..11 TTY open attempt, open, close, ioctl, read, write.
//    12..14 accepted HCI command, delivered radio event, refused vendor command.
//    15..30 as above. 17/18 track custom service bootstrap as of run 156.
//    Distinguish publication from peer, boot/init, actual TTY open and HCI traffic.
// 1: last error, stage (query/open/ioctl/read/write = 1..5, launchctl = 6..13) << 16 | errno.
// 2: last failed ioctl. 3: last command accepted by UART.
// 4/5: last command acknowledgement / last radio error, event:8 status:8
//      opcode:16 (LE subevent for LE Meta, zero for other non-command events).
// 6: bits 0..9 Inquiry, LE scan enable, Inquiry result, LE report, connect
//    request, connected, pairing request, authenticated, encrypted, SSP complete.
// 7: last locally rejected vendor opcode.
#ifdef __cplusplus
extern "C" {
#endif
void yoga_bt_read_state(struct yoga_bt_state *);
void yoga_bt_register(void);
void yoga_bt_host(uint32_t *);
void yoga_bt_launch(uint32_t *);
void yoga_bt_xpc(uint32_t *);
uint32_t yoga_diag_status(void);
void yoga_bt_mark(unsigned bit);
void yoga_bt_observe(uint32_t flags);
void yoga_bt_error(unsigned stage, int error, uint32_t ioctl);
void yoga_bt_frame(const uint8_t *p, size_t n, int local);
#ifdef __cplusplus
}
#endif
