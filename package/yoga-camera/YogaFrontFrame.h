#ifndef YOGA_FRONT_FRAME_H
#define YOGA_FRONT_FRAME_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YOGA_FRONT_WIDTH = 1920,
    YOGA_FRONT_HEIGHT = 1080,
    YOGA_FRONT_ROW = YOGA_FRONT_WIDTH * 4
};

enum yoga_front_mode {
    YOGA_FRONT_IMAGE = 1,
    YOGA_FRONT_TEST_PATTERN = 2
};

enum yoga_front_result {
    YOGA_FRONT_OK,
    YOGA_FRONT_BAD_DESTINATION,
    YOGA_FRONT_BAD_FRAME,
    YOGA_FRONT_SHUTTER_BLOCKED
};

/*
 * User-space, one immutable X1E v1 packet per call. No capture or device I/O.
 * The caller owns both buffers exclusively through return. Supply disjoint
 * buffers and a full pitch * 1080 writable bytes including row padding.
 * Never publish a failed conversion. Invalid or overlapping destinations are
 * untouched. Other failures clear the destination to avoid stale imagery.
 */
enum yoga_front_result yoga_front_bgra(const void *packet, size_t packet_bytes,
                                       enum yoga_front_mode expected,
                                       uint8_t *bgra, size_t capacity, uint32_t pitch);

#ifdef __cplusplus
}
#endif
#endif
