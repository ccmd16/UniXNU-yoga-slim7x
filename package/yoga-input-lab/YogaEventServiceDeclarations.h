/* SPDX-License-Identifier: MIT */
#pragma once
/*
 * This ABI adapter only needs the class declarations and IOHIDEvent pointers,
 * not private event payload structs. Apple's pinned declaration header has
 * an explicit non-private variant: the class body is the same, but omits
 * IOHIDEvent.h and marks IOHIDEventService deprecated. Keep KERNEL_PRIVATE
 * unchanged everywhere else and check the real SDK object's size, every
 * discriminator and original method bindings before permitting prelink.
 */
#include <TargetConditionals.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/hidsystem/IOHIDTypes.h>
#include <IOKit/hid/IOHIDInterface.h>
#include <IOKit/hid/IOHIDElement.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDPrivateKeys.h>
#pragma push_macro("KERNEL_PRIVATE")
#undef KERNEL_PRIVATE
#include <IOKit/hidevent/IOHIDEventService.h>
#pragma pop_macro("KERNEL_PRIVATE")
