#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile the actual patched AllocateSpan and exercise 83ED allocation choices."""
from pathlib import Path
import os, subprocess, shutil, sys, tempfile

root = Path(__file__).resolve().parents[1]
source = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as temp:
    tree = Path(temp)
    d = tree / 'DarwinBootPkg/Driver'
    d.mkdir(parents=True)
    for name in ('DarwinBoot.c','MemoryWindow.h','Entry.S'):
        shutil.copyfile(source/'DarwinBootPkg/Driver'/name, d/name)
    subprocess.run([sys.executable,'-B',str(root/'tools/patch-darwinboot-el2.py'),
                    '--driver-dir', str(tree)],check=True)
    text=(d/'DarwinBoot.c').read_text()
    assert text.count('AllocateSpan (')==3 and text.count('YogaHighStart (')==2
    assert '(ConfigWindowSize == 0x200000000ULL)' in text and '(OutsideCapacity == 64)' in text
    portion=text[text.index('STATIC\nUINT64\nYogaHighStart ('):text.index('// The image behind the kernel:')]
    host=(source/'Test/test-memory-window.py').read_text()
    header=host[host.index('#include <stdint.h>'):host.index('UINT64 start(const void *map')]
    c = header + r"""
#include <assert.h>
#include <stdio.h>
typedef int EFI_STATUS;
typedef uint64_t EFI_PHYSICAL_ADDRESS;
typedef unsigned short CHAR16;
typedef struct {UINT64 Base;} KERNEL;
#define BLOCK_SIZE 0x200000ULL
#define EFI_ERROR(x) ((x)!=0)
#define EFI_OUT_OF_RESOURCES 9
#define EFI_SIZE_TO_PAGES(n) (((n)+4095)/4096)
#define AllocateAddress 2
#define FreePool(map) ((void)0)
#define UnicodeSPrint(...) ((void)Line)
#define DiagDraw(...) ((void)0)
#define GiB (1ULL<<30)
#define TEST_Low 0x880000000ULL
#define TEST_Top 0x1000000000ULL
#define TEST_Bias 0x4000ULL
#define TEST_Head (GiB/2)
#define TEST_Win (8*GiB)
#define Len(x) (sizeof(x)/sizeof((x)[0]))
#define Run(a,n) {EfiConventionalMemory,(a),0,(n)/4096,0}
static EFI_MEMORY_DESCRIPTOR map[]={Run(TEST_Low,TEST_Top-TEST_Low)};
static UINT64 tried[8];
static unsigned attempts, fail;
static int GetMap(EFI_MEMORY_DESCRIPTOR **p,UINTN *cap,UINTN *n,UINTN *k,UINTN *s){
    *p=map; *n=*cap=sizeof(map);*k=7;*s=sizeof(*map);return 0;
}
static int allocate(int mode, int type, UINT64 pages, UINT64 *addr){
    assert(mode==AllocateAddress && type==EfiLoaderCode && pages==TEST_Head/4096 && attempts<Len(tried));
    tried[attempts++]=*addr;
    return attempts<=fail?EFI_OUT_OF_RESOURCES:0;
}
static struct {int (*AllocatePages)(int,int,UINT64,UINT64*);} services={allocate}, *gBS=&services;
""" + portion + r"""
int main(void){
    const UINT64 high=TEST_Top-GiB/4-TEST_Win-BLOCK_SIZE+TEST_Bias;
    KERNEL kernel={0xfffffff007004000ULL};
    UINT64 where;
    assert(!AllocateSpan(&kernel,TEST_Win,TEST_Head,&where,TRUE) && where==high && attempts==1);
    attempts=0;fail=1;
    assert(!AllocateSpan(&kernel,TEST_Win,TEST_Head,&where,TRUE) && where==TEST_Low+TEST_Bias && tried[0]==high && attempts==2);
    attempts=0;fail=2;
    assert(AllocateSpan(&kernel,TEST_Win,TEST_Head,&where,TRUE)==EFI_OUT_OF_RESOURCES && !where && attempts==2);
    attempts=fail=0;
    assert(!AllocateSpan(&kernel,6*GiB,TEST_Head,&where,FALSE) && where==TEST_Low+TEST_Bias && attempts==1);
    attempts=0;
    assert(!AllocateSpan(&kernel,TEST_Win,TEST_Head,&where,FALSE) && where==TEST_Low+TEST_Bias && attempts==1);
    EFI_MEMORY_DESCRIPTOR holes[]={Run(TEST_Low,5*GiB),Run(TEST_Low+6*GiB,6*GiB)};
    EFI_MEMORY_DESCRIPTOR ok[]={Run(TEST_Low,10*GiB),Run(TEST_Top-10*GiB,10*GiB)};
    #define HIGH(m) YogaHighStart(m,sizeof(m),sizeof(*m),TEST_Bias,TEST_Win,TEST_Head)
    assert(HIGH(ok)==high && HIGH(holes)==0);
    assert(!YogaHighStart(map,sizeof(map),0,TEST_Bias,TEST_Win,TEST_Head));
    assert(!YogaHighStart(map,sizeof(map)-1,sizeof(*map),TEST_Bias,TEST_Win,TEST_Head));
    assert(!YogaHighStart(map,sizeof(map),sizeof(*map),TEST_Bias,6*GiB,TEST_Head));
    assert(!YogaHighStart(map,sizeof(map),sizeof(*map),TEST_Bias,TEST_Win,TEST_Win+1));
    map[0].Attribute=EFI_MEMORY_RUNTIME; assert(!HIGH(map));map[0].Attribute=0;
    map[0].NumberOfPages=UINT64_MAX; assert(!HIGH(map));map[0].NumberOfPages=30*GiB/4096;
    for(unsigned type=0;type<=14;type++){
        map[0].Type=type;
        assert(HIGH(map)==(type==EfiConventionalMemory?high:0));
    }
    map[0].Type=EfiConventionalMemory;
    for(unsigned i=0;i<4096;++i) {
        UINT64 end=TEST_Low+TEST_Win+((UINT64)i<<21);
        map[0].NumberOfPages=(end-TEST_Low)/4096;
        UINT64 a=HIGH(map);
        if(i<256)assert(!a);
        else assert(a>=TEST_Low && a+TEST_Win+GiB/4<=end && (a%BLOCK_SIZE)==TEST_Bias);
    }
    puts("PASS same AllocateSpan, 4096 capacities, holes, runtime, overflow, failed allocation, 6 GiB fallback");
}
"""
    (d/'check.c').write_text(c)
    flags=['-fsanitize=address,undefined','-fno-sanitize-recover=all'] if os.getenv('SANITIZE') else []
    subprocess.run([os.getenv('CC','clang'),'-std=c11','-O2','-Werror','-Wall','-Wno-unused-function',
                    *flags,'check.c','-o','check'],cwd=d,check=True)
    subprocess.run([str(d/'check')],cwd=d,check=True)
