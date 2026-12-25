#!/usr/bin/env python3
"""Check x64 and PE32 automatic code checks and Wine Mono recognition."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / "source/runtime.c").read_text()
assert "WINE_MONO_AOT=interp" not in src
assert "nx_fex_program_value( option," in src and "main_image_info.Machine == IMAGE_FILE_MACHINE_AMD64, runtime_guest_image.size != 0, runtime_managed_x86" in src
a = src.index("static int managed_x86_image(")
b = src.index("\n}", a) + 2
detect = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include "fex_options.h"
#define FIELD_OFFSET(t,f) offsetof(t,f)
#define IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR 14
#define IMAGE_FILE_MACHINE_I386 0x14c
#define IMAGE_NT_OPTIONAL_HDR32_MAGIC 0x10b
typedef size_t SIZE_T;
typedef struct { uint32_t VirtualAddress, Size; } IMAGE_DATA_DIRECTORY;
typedef struct { unsigned Magic, NumberOfRvaAndSizes; IMAGE_DATA_DIRECTORY DataDirectory[16]; } IMAGE_OPTIONAL_HEADER32;
typedef struct {
    struct { unsigned Machine, SizeOfOptionalHeader; } FileHeader;
    IMAGE_OPTIONAL_HEADER32 OptionalHeader;
} IMAGE_NT_HEADERS32;
''' + src[a:b] + r'''
int main(void)
{
    IMAGE_NT_HEADERS32 nt = {0};
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt.FileHeader.SizeOfOptionalHeader = sizeof(nt.OptionalHeader);
    nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    nt.OptionalHeader.NumberOfRvaAndSizes = 16;
    IMAGE_DATA_DIRECTORY *clr = nt.OptionalHeader.DataDirectory + 14;
    const struct nx_fex_option *smc = nx_fex_options + NX_FEX_SMC;
    assert(!managed_x86_image(&nt,0x27a000));
    clr->VirtualAddress = 0x2008; clr->Size = 72;
    assert(managed_x86_image(&nt,0x27a000));
    assert(!strcmp(nx_fex_runtime_value(smc,"auto",1),"mtrack"));
    assert(!strcmp(nx_fex_runtime_value(smc,"none",1),"none"));
    assert(!strcmp(nx_fex_runtime_value(smc,"full",1),"full"));
    assert(!strcmp(nx_fex_runtime_value(smc,"auto",0),"none"));
    // AMD64 has neither a PE32 alias nor a managed x86 header.
    assert(!strcmp(nx_fex_program_value(smc,NULL,1,0,0),"mtrack"));
    assert(!strcmp(nx_fex_program_value(smc,"AUTO",1,0,0),"mtrack"));
    assert(!strcmp(nx_fex_program_value(smc,"invalid",1,0,0),"mtrack"));
    assert(!strcmp(nx_fex_program_value(smc,"none",1,0,0),"none"));
    assert(!strcmp(nx_fex_program_value(smc,"Full",1,0,0),"full"));
    assert(!strcmp(nx_fex_program_value(smc,"MTrack",1,0,0),"mtrack"));
    for (int alias=0;alias<2;alias++) {
        assert(!strcmp(nx_fex_program_value(smc,NULL,0,alias,1),"mtrack"));
        assert(!strcmp(nx_fex_program_value(smc,NULL,0,alias,0),alias ? "mtrack" : "none"));
        for (int i=0;i<NX_FEX_OPTION_COUNT;i++) {
            const struct nx_fex_option *opt=nx_fex_options+i;
            const int ordered=i==NX_FEX_TSO || i==NX_FEX_VECTOR_TSO || i==NX_FEX_MEMCPY_TSO || i==NX_FEX_HALF_BARRIER;
            const int off=i==NX_FEX_X87_REDUCED;
            const char *expected=ordered ? "1" : off ? "0" : nx_fex_runtime_value(opt,NULL,1);
            assert(!strcmp(nx_fex_program_value(opt,NULL,0,alias,1),expected));
            assert(!strcmp(nx_fex_program_value(opt,"invalid",0,alias,1),expected));
            assert(!strcmp(nx_fex_program_value(opt,NULL,0,alias,0),nx_fex_runtime_value(opt,NULL,alias)));
            for (int v=0;v<opt->value_count;v++)
                assert(!strcmp(nx_fex_program_value(opt,opt->values[v],0,alias,1),
                               nx_fex_runtime_value(opt,opt->values[v],1)));
        }
    }
    assert(!managed_x86_image(&nt,0x204f));
    nt.FileHeader.Machine = 0x8664;
    assert(!managed_x86_image(&nt,0x27a000));
    nt.FileHeader.Machine = IMAGE_FILE_MACHINE_I386;
    nt.OptionalHeader.NumberOfRvaAndSizes = 14;
    assert(!managed_x86_image(&nt,0x27a000));
    nt.OptionalHeader.NumberOfRvaAndSizes = 16;
    nt.FileHeader.SizeOfOptionalHeader = 4;
    assert(!managed_x86_image(&nt,0x27a000));
}
'''
fex = Path(os.environ.get("WINE_NX_FEX_DIR", root / "toolchains/fex-2612"))
tracker = (fex / "Source/Windows/Common/InvalidationTracker.cpp").read_text()
a = tracker.index("  bool MonoRuntime =")
b = tracker.index("  if (MonoHacks && MonoRuntime)", a)
recognize = r'''
#include <cassert>
#include <string_view>
#define FEX_NX_GUEST_IMAGE
bool mono(std::string_view Name) {
''' + tracker[a:b] + r'''
    return MonoRuntime;
}
int main() {
    assert(mono("libmono-2.0-x86.dll"));
    assert(mono(R"(C:\windows\mono\mono-2.0\bin\LibMono-2.0-X86.DLL)"));
    assert(mono("sdmc:/game/libmono-2.0-x86.dll"));
    assert(mono("mono-2.0-bdwgc.dll") && mono("mono.dll"));
    assert(!mono("") && !mono("mono.exe") && !mono("libmono-2.0-x86.dll.old"));
    assert(!mono("otherlibmono-2.0-x86.dll") && !mono("libmono-2.0-x86.dll/other.dll"));
}
'''
with tempfile.TemporaryDirectory() as tmp:
    for name, code, compiler, standard in (("detect.c", detect, "cc", "c11"),
                                           ("recognize.cpp", recognize, "c++", "c++20")):
        path = Path(tmp) / name
        path.write_text(code)
        subprocess.run([compiler, "-std="+standard, "-D__SWITCH2__", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-I", str(root / "source"), str(path),
                        "-o", str(path.with_suffix(""))], check=True)
        subprocess.run([str(path.with_suffix(""))], check=True)
print("PE32 CLR bounds, AMD64 and x86 SMC settings and Wine Mono module recognition passed")
