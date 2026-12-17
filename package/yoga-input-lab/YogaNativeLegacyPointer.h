/* SPDX-License-Identifier: MIT */
#pragma once
#include "YogaPointerWorker.h"

class IOService;
/* Experimental source only. It must be compiled with the exact profile */
extern "C" IOService *yoga_native_pointer_start(IOService *,const struct yoga_input_session *);
extern "C" bool yoga_native_pointer_deliver(IOService *,const struct yoga_legacy_pointer_report *);
extern "C" void yoga_native_pointer_stop(IOService *);
