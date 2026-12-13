// SPDX-License-Identifier: MIT
#pragma once

// Read-only subset of the sheng-macos-link-lab 5ca6b8b status protocol.
// Yoga has no userspace watchdog subscription. No APSS control or check-ins.
struct YogaWatchdogStatus {
    enum Reply { Scalar, Pair, BadShape, Unsupported };
    // macOS watchdogd opens IOWatchdog with client type 1; type 0 is the
    // default read-only client type. Reject other types explicitly.
    static constexpr bool allowType(uint32_t type) {
        return type == 0 || type == 1;
    }
    static Reply query(uint32_t selector, uint32_t inputs, uint32_t outputs,
                       bool hasScalar, bool inputData, bool outputDescriptor,
                       uint32_t capacity, bool hasBuffer) {
        if (selector != 0 && selector != 5 && selector != 9) return Unsupported;
        if (inputs || inputData || outputDescriptor) return BadShape;
        if (selector == 9)
            return !outputs && capacity >= 2 && hasBuffer ? Pair : BadShape;
        return outputs == 1 && hasScalar && !capacity ? Scalar : BadShape;
    }
};
