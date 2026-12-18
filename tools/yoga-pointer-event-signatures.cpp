// SPDX-License-Identifier: MIT
// Syntax-only witness, never a subclass definition to instantiate or link.
#ifndef YOGA_POINTER_SIGNATURE_ONLY
#error "Use -fsyntax-only with the applicable, reviewed kernel header include path"
#endif
#include <IOKit/hidevent/IOHIDEventService.h>

template <typename A, typename B> struct YogaSameType { static constexpr bool value=false; };
template <typename A> struct YogaSameType<A,A> { static constexpr bool value=true; };

class YogaPointerSignatureWitness : public IOHIDEventService {
    using Relative = void (IOHIDEventService::*)(AbsoluteTime,SInt32,SInt32,UInt32,IOOptionBits);
    using Wheel = void (IOHIDEventService::*)(AbsoluteTime,SInt32,SInt32,SInt32,IOOptionBits);
    using FixedPointer = void (IOHIDEventService::*)(AbsoluteTime,IOFixed,IOFixed,UInt32,IOOptionBits);
    using FixedWheel = void (IOHIDEventService::*)(AbsoluteTime,IOFixed,IOFixed,IOFixed,IOOptionBits);

    static_assert(sizeof(AbsoluteTime)==8 && sizeof(SInt32)==4 && sizeof(UInt32)==4 &&
                  sizeof(IOFixed)==4 && sizeof(IOOptionBits)==4,"unexpected timestamp/fixed scalar size");
    static_assert(YogaSameType<Relative,decltype(&YogaPointerSignatureWitness::dispatchRelativePointerEvent)>::value,
                  "integer relative pointer signature changed");
    static_assert(YogaSameType<Wheel,decltype(&YogaPointerSignatureWitness::dispatchScrollWheelEvent)>::value,
                  "integer wheel signature changed");
    static_assert(YogaSameType<FixedPointer,decltype(&YogaPointerSignatureWitness::dispatchRelativePointerEventWithFixed)>::value,
                  "fixed-point pointer signature changed");
    static_assert(YogaSameType<FixedWheel,decltype(&YogaPointerSignatureWitness::dispatchScrollWheelEventWithFixed)>::value,
                  "fixed-point wheel signature changed");
};
