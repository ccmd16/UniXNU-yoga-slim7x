#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Execute the producer and observer fragments without IOKit or a live device."""
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

repo = Path(__file__).resolve().parents[1]
scripts = repo / 'scripts'
driver = Path(sys.argv[1]) / 'drivers/Adreno740'
pinned = runpy.run_path(str(scripts/'yoga_adreno_source.py'))['materialize'](driver)
patch = runpy.run_path(str(scripts/'yoga_gpu_observers.py'))['publisher']
publisher = patch(pinned['NativeAdrenoPublish.cpp'])
assert 'SubmitManifestFlex' not in publisher
build = (scripts/'build-yoga-adreno.py').read_text()
assert 'yoga_submit_manifest' not in build and 'yoga_gpu_observers.py' in build
try:
    patch('NativeAdrenoMethodSubmitManifestFlex\n' + pinned['NativeAdrenoPublish.cpp'])
except ValueError:
    pass
else:
    raise AssertionError('unexpected Flex profile')
bundle = (repo/'tools/build-yoga-gpu-addon-ci.py').read_text()
assert 'yoga_compositor.py' not in bundle and 'yogaClearPipeline' not in bundle


def grab(code, start, end):
    i = code.index(start)
    return code[i:code.index(end,i)]


host = r"""
#include <cstdint>
#include <cassert>
#include <cstring>
using io_service_t = unsigned;
using io_connect_t = unsigned;
const int kIOReturnUnsupported = -42;
const int kernel_task = 0;
static const char *process="WindowServer";
static void proc_selfname(char *n,unsigned len) { assert(strlen(process)<len);strcpy(n,process); }
static bool isRenderServer(char *n,unsigned len) {return !strncmp(n,"WindowServer",len);}
#define TARGET_OS_OSX 1
""" + grab(publisher, 'static uint32_t yogaFlow', 'extern "C" unsigned yoga_ui_event') + """
static int receive(uint32_t type,unsigned owningTask) {
""" + grab(publisher,'    // Reserved numeric observations','    if((type>>16)==NativeAdrenoPluginOpenType') + """
    return 7;
}
static int mark(uint32_t value, unsigned owningTask) {
""" + grab(publisher,'        if (owningTask != kernel_task && value >= 0x5921u', '            __atomic_fetch_or(&yogaPluginMilestones') + """
    }
    return 7;
}
static unsigned calls;
static int mach_task_self(){ return 1; }
static void IOServiceOpen(unsigned port,unsigned task,unsigned t, unsigned *connection) {
    assert(port==88 && !*connection); assert(receive(t,task)==kIOReturnUnsupported);
    ++calls;
}
static void IOServiceClose(unsigned) { assert(false); }
""" + grab(bundle,'[[maybe_unused]] static void yoga_ws_flow','\n}\n') + """
}
static void submit(unsigned method,unsigned status) {
    constexpr unsigned NativeAdrenoMethodSubmitManifest=19;
    struct Conn { char name_[20]; } c{}, *connection=&c;
    proc_selfname(c.name_,sizeof(c.name_));
""" + grab(publisher,'            if (method == NativeAdrenoMethodSubmitManifest)', '            yogaLastSubmitStatus = ') + """
}
int main() {
    uint32_t v[13]{},f[7]{};
    assert(receive(0x41475921,1)==7);
    assert(receive(0x5a000070,0)==-42);
    assert(receive(0x5ac00070,1)==-42);
    yoga_ws_flow(88,7,2); yoga_ws_flow(0,0,1);
    assert(!calls);
    process="WindowServerHelper";
    yoga_ws_flow(88,0,42); mark(0x5921,1);
    yoga_gpu_ws(v);yoga_gpu_flow(f);
    assert(!v[2] && !v[3] && !f[2]);
    process="WindowServer";
    for (unsigned i=0;i<6;++i)yoga_ws_flow(88,i,i==4?123456:i*417u);
    yoga_gpu_ws(v);
    assert(v[2]==63 && !v[3] && v[4]==417 && v[7]==1234 && v[8]==2085);
    yoga_ws_flow(88,3,UINT32_MAX);
    for(unsigned i: {0x5921u,0x5922u,0x5925u})mark(i,1);
    yoga_gpu_flow(f);
    assert(!f[0] && !f[1] && f[2] && f[3] && !f[4] && !f[5] && f[6]);
    submit(5,0);submit(19,0);submit(19,9);
    process="Dock";mark(0x5901,1);mark(0x5904,1);submit(19,0);submit(5,17);
    process="DockHelper";mark(0x5902,1);submit(5,0);
    yoga_gpu_ws(v);
    process="WindowServer";
    mark(0x5926,1);mark(0x592c,1);mark(0x592d,1);mark(0x5939,1);yoga_gpu_ws(v);
    assert(v[2]==(63u|64u|4096u|8192u|(1u<<25)));
    mark(0x593a,1);mark(0x593e,1);mark(0x593f,1);yoga_gpu_ws(v);
    assert((v[2]&0xc4000000u)==0xc4000000u);
    mark(0x5950,0); mark(0x5958,0); mark(0x5956,0);
    assert(!yoga_gpu_ab());
    for (unsigned i=0;i<6;++i)mark(0x5950+i,1);
    process="Dock";mark(0x5958,1);
    assert(yoga_gpu_ab()==63);
    process="System Settings";
    for (unsigned i=6;i<15;++i)mark(0x5950+i,1);
    process="KeyboardSetupAs";mark(0x595f,1);
    assert(yoga_gpu_ab()==0xffffu);
    process="WindowServerHelper";mark(0x5958,1);
    assert(yoga_gpu_ab()==0xffffu);
    process="WindowServer";
    for (unsigned i=6;i<16;++i) {
        mark(0x5950+i,1);
        assert(yoga_gpu_ab()==(1u<<(i+11))-1);
    }
    process="Dock";mark(0x5967,1);mark(0x5968,1);
    process="WindowServerHelper";mark(0x5967,1);
    process="WindowServer";mark(0x5967,0);
    assert(yoga_gpu_ab()==0x03ffffffu);
    for (unsigned i=1;i<=7;++i) {
        mark(0x5960+i,1);
        assert(yoga_gpu_ab()==(0x03ffffffu|(i<<26)|(i<<29)));
        mark(0x5960,1);
        assert(yoga_gpu_ab()==(0x03ffffffu|(i<<29)));
    }
    mark(0x5967,1);mark(0x5968,1);
    assert(yoga_gpu_ab()==0xe000ffffu);
    mark(0x5958,1);
    assert(yoga_gpu_ab()==0xe004ffffu);
    yoga_gpu_ws(v);assert((v[2]&0xc4000000u)==0xc4000000u);
    assert(v[0]==2 && v[1]==1 && v[6]==0x1fffff && v[9]==9 &&
           v[10]==1 && v[11]==1 && v[12]==17);
}
"""
with tempfile.TemporaryDirectory() as td:
    exe = Path(td)/'observers'
    subprocess.run(['clang++','-x','c++','-std=c++17','-include','initializer_list',
                    '-fsanitize=address,undefined','-Wall','-Wextra','-Werror','-',
                    '-o',exe],input=host,text=True,check=True)
    subprocess.run([exe],check=True)
print('PASS pinned manifest ABI, sampled WS counters and wait time, Dock milestones and isolation')
