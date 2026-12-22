# SPDX-License-Identifier: MIT
"""Prepare the board adapter in isolation, leaving GopFramebuffer untouched."""

from hashlib import sha256
from pathlib import Path
import subprocess
import tempfile


# UniXNU/GopFramebuffer 2bb3503f0d6206a14011abe5104448e82700f19d.
# No fuzzy matches to a new layout. Review the patch on each pin update.
SOURCE = "59b4473102808d2ccf8e946d35e813e251f94c0de42fba6de97859c4b9641643"
HERE = Path(__file__).resolve().parent


def brightness_header(header, abi):
    """Declare swap_submit on its real introducing class, retaining all slot checks."""
    # sqlsec/Snapdragon-Hackintosh c0d3d987 native-display/IOMobileFramebufferABI.h.
    # Preserve the first 13 virtuals after IOService so the compiler sees the
    # same origin for slot 284. The legacy class still binds each original body.
    prefix = (
        'void has_multiple_dcp(bool *,bool *)',
        'IOReturn get_dcp_rolename(char *,unsigned)',
        'bool supports_write_debug_info()',
        'IOReturn swapping_client_did_start(IOMobileFramebufferUserClient *)',
        'IOReturn swapping_client_will_stop(IOMobileFramebufferUserClient *)',
        'IOReturn first_client_open()', 'IOReturn last_client_close()',
        'IOReturn rotate_surface(unsigned,unsigned,unsigned)',
        'IOReturn default_fb_surface(unsigned,unsigned)', 'IOReturn get_framebuffer_id()',
        'IOReturn swap_wait(IOMobileFramebufferUserClient *,unsigned,unsigned,unsigned)',
        'IOReturn swap_start(unsigned *,IOUserClient *)',
        'IOReturn swap_submit(IOMFBSwapRec *,IOUserClient *,unsigned *)',
    )
    if (abi['build'] != '26C5035r' or len(abi['slots']) != 483 or abi['base_slots'] != 272
            or int(abi['instance_size'], 16) != 0x23a0 or abi['display']['current'] != 8192
            or [abi['request'][key] for key in ('masks', 'swap_info_a', 'surfaces', 'next')]
            != [1144, 1072, 3336, 4040]
            or [int(abi['slots'][i][1], 16) for i in (284, 397)] != [0x7dea, 0x05d1]):
        raise ValueError('Review Yoga brightness against changed display ABI')
    base = 'class IOMobileFramebufferLegacy : public IOService {'
    if header.count(base) != 1:
        raise ValueError('Unexpected legacy framebuffer declaration')
    header = header.replace(base, '''struct IOMFBSwapRec;
class IOUserClient;
class IOMobileFramebufferUserClient;
class IOMobileFramebuffer : public IOService {
    OSDeclareAbstractStructors(IOMobileFramebuffer)
public:
''' + ''.join(f'    virtual {method} = 0;\n' for method in prefix) +
        '};\nclass IOMobileFramebufferLegacy : public IOMobileFramebuffer {')
    methods = {272+i: method+' override' for i, method in enumerate(prefix)}
    methods[397] = 'IOReturn set_brightness_gated(int)'
    for i, method in methods.items():
        old = f'virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();'
        if header.count(old) != 1:
            raise ValueError(f'Unexpected legacy framebuffer slot {i}')
        header = header.replace(old, f'virtual {method};')
    return header


def materialize(text, *, retire, provider):
    if sha256(text.encode()).hexdigest() != SOURCE:
        raise ValueError("Review Yoga display adapter against changed GopFramebuffer input")
    if provider and not retire:
        raise ValueError("IOSurface provider requires the paired display profile")
    with tempfile.TemporaryDirectory() as stage:
        path = Path(stage) / "NativeLegacyDisplay.cpp"
        path.write_bytes(text.encode())
        # Retain upstream 33e1ccbd's four queue changes on the paired profile.
        patches = (["gop-retire.patch"] if retire else []) + ["yoga-display.patch", "yoga-flip.patch"]
        if provider:
            patches.append("yoga-retirement.patch")
        for patch in patches:
            subprocess.run(["git", "apply", "--no-index", "--whitespace=error", HERE / patch],
                           cwd=stage, check=True)
        result = path.read_text()
    if provider:
        result = "#define YOGA_IOSURFACE_PROVIDER 1\n" + result
    return result + '\n#include "../yoga-display/YogaBacklightService.inc"\n'
