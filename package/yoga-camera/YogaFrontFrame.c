/* User-space adapter for the sqlsec/Snapdragon-Hackintosh OV02C10 ISP. */
#ifdef KERNEL
#error "The CPU image processor is only for user space"
#endif
#include "YogaFrontFrame.h"
#include "X1ECameraABI.h"
#include "x1e_isp.h"

enum {
    sensor_width = 1928, sensor_height = 1092,
    raw_stride = ((sensor_width / 4 * 5) + 15) & ~15,
    payload_bytes = raw_stride * sensor_height,
    crop_x = (sensor_width - YOGA_FRONT_WIDTH) / 2,
    crop_y = (sensor_height - YOGA_FRONT_HEIGHT) / 2
};

_Static_assert(sizeof(struct x1e_cam_live_header) == 120 &&
               offsetof(struct x1e_cam_live_header, shutter) == 96 &&
               X1E_CAM_LIVE_VERSION == 1, "review camera ABI");
_Static_assert(sensor_width <= X1E_ISP_MAX_WIDTH && sensor_width % 4 == 0 &&
               (crop_x | crop_y) % 2 == 0, "preserve GRBG phase");

enum yoga_front_result yoga_front_bgra(const void *packet, size_t packet_bytes,
                                       enum yoga_front_mode expected,
                                       uint8_t *bgra, size_t capacity, uint32_t pitch)
{
    if (!bgra || pitch < YOGA_FRONT_ROW || pitch > capacity / YOGA_FRONT_HEIGHT)
        return YOGA_FRONT_BAD_DESTINATION;
    const size_t span = (size_t)pitch * YOGA_FRONT_HEIGHT;
    const uintptr_t src = (uintptr_t)packet, dst = (uintptr_t)bgra;
    if (packet && (src < dst ? dst - src < packet_bytes : src - dst < span))
        return YOGA_FRONT_BAD_DESTINATION;

    struct x1e_cam_live_header h;
    if (!packet || packet_bytes != sizeof(h) + payload_bytes)
        goto malformed;
    memcpy(&h, packet, sizeof(h));  /* Packet alignment is unconstrained. */
    if (h.magic != X1E_CAM_LIVE_MAGIC || h.version != X1E_CAM_LIVE_VERSION ||
        h.header_bytes != sizeof(h) || h.width != sensor_width ||
        h.height != sensor_height || h.stride != raw_stride ||
        h.frame_bytes != payload_bytes || h.bayer != X1E_CAM_BAYER_GRBG ||
        h.black_level != 64 || (expected != YOGA_FRONT_IMAGE &&
        expected != YOGA_FRONT_TEST_PATTERN) || h.mode != (uint32_t)expected)
        goto malformed;
    for (size_t i = 0; i < sizeof(h.reserved)/sizeof(h.reserved[0]); ++i)
        if (h.reserved[i]) goto malformed;

    /* Require positive open evidence even for test patterns. Never inspect
     * the scene or derive white balance from a blocked frame. */
    if (h.shutter != X1E_CAM_SHUTTER_VALID) {
        memset(bgra, 0, span);
        return YOGA_FRONT_SHUTTER_BLOCKED;
    }

    const uint8_t *raw = (const uint8_t *)packet + sizeof(h);
    struct x1e_isp isp;
    x1e_isp_init(&isp, h.black_level);
    if (expected == YOGA_FRONT_IMAGE) {
        float means[3];
        x1e_isp_means(raw, raw_stride, sensor_width, sensor_height, h.black_level, means);
        x1e_isp_gray_world(&isp, means, 1.0f);
    }
    x1e_isp_process(&isp, raw, raw_stride, sensor_width, sensor_height, crop_x, crop_y,
                    YOGA_FRONT_WIDTH, YOGA_FRONT_HEIGHT, bgra, pitch, X1E_ISP_BGRA, 0);
    if (pitch > YOGA_FRONT_ROW)
        for (size_t y = 0; y < YOGA_FRONT_HEIGHT; ++y)
            memset(bgra + y * pitch + YOGA_FRONT_ROW, 0, pitch - YOGA_FRONT_ROW);
    return YOGA_FRONT_OK;

malformed:
    memset(bgra, 0, span);
    return YOGA_FRONT_BAD_FRAME;
}
