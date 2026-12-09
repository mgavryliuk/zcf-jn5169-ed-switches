#!/usr/bin/env python3
"""
Build the button scanner test (real app_buttons.c + real device_config.c).

The test itself provides the stubs it needs (the DIO access, the timer, the
event senders, the ZCL cluster lookup). Everything else that the firmware
references but the test never exercises is stubbed out here, so the test
stays a test of the button scanner and nothing else.

The INLINE macro of the SDK is "extern inline", which the host compiler
would emit into every translation unit; the hostshim port of jendefs.h turns
it into "static inline" (the same port the flow harness uses).
"""
import json
import os
import subprocess
import sys
import tempfile

# Every path is derived from the location of this script: the harness sits
# in <repo>/test and the firmware it tests is the repository itself.
HERE = os.path.dirname(os.path.abspath(__file__))
TEST = HERE
REPO = os.path.abspath(os.path.join(HERE, ".."))
TREE = REPO
OUT = os.path.join(tempfile.gettempdir(), "wxkg_test_buttons")

SOURCES = [
    TEST + "/test_buttons.c",
    TREE + "/firmwares/common/src/app_buttons.c",
    TREE + "/firmwares/WXKG11LM/device_config.c",
]

# provided by the test itself
PROVIDED = {
    "_APP_cbTimerButtonScan", "_APP_vConfigureButtons", "_APP_vBlinkLed",
    "_APP_vSendButtonEvent", "_APP_vSendResetDeviceEvent",
    "_ZTIMER_eStart", "_ZTIMER_eStop", "_ZTIMER_eGetState",
    "_eZCL_SearchForClusterEntry",
    "_u32AHI_DioInterruptStatus", "_u32AHI_DioReadInput",
    "_vAHI_DioSetDirection", "_vAHI_DioSetPullup",
    "_vAHI_DioInterruptEdge", "_vAHI_DioInterruptEnable",
}


def undefined(objects):
    out = set()
    for o in objects:
        r = subprocess.run(["nm", "-u", o], capture_output=True, text=True)
        for line in r.stdout.splitlines():
            line = line.strip()
            if line:
                out.add(line)
    return out


def main():
    flags = json.load(open(os.path.join(TEST, "flow", "ccflags.json")))
    flags = ["-I" + os.path.join(REPO, f[2:]) if f.startswith("-I") else f
             for f in flags]
    flags[0] = "clang"
    # The stubs come last: they must win over the SDK headers of the same
    # name (zcl.h, jendefs.h). The hostshim is already the first include
    # of ccflags.json, so the patched jendefs.h is found first everywhere.
    incs = ["-I" + TEST + "/stubs"]

    objs = []
    for i, src in enumerate(SOURCES):
        obj = os.path.join(tempfile.gettempdir(), "wxkg_tb%d.o" % i)
        r = subprocess.run(flags + incs + ["-c", src, "-o", obj],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print("COMPILE FAILED:", src)
            print(r.stderr[:4000])
            return 1
        objs.append(obj)

    need = sorted(undefined(objs) - PROVIDED)
    stub = os.path.join(tempfile.gettempdir(), "wxkg_tb_stubs.c")
    with open(stub, "w") as f:
        f.write("/* auto-generated stubs: referenced by the button test, never exercised */\n")
        for n in need:
            f.write("__attribute__((weak)) void %s(void) {}\n" % n.lstrip("_"))
    r = subprocess.run(flags + incs + ["-c", stub, "-o", os.path.join(tempfile.gettempdir(), "wxkg_tb_stubs.o")],
                       capture_output=True, text=True)
    if r.returncode != 0:
        print("STUB COMPILE FAILED")
        print(r.stderr[:4000])
        return 1

    r = subprocess.run(["clang"] + objs + [os.path.join(tempfile.gettempdir(), "wxkg_tb_stubs.o"), "-fsanitize=address,undefined", "-o", OUT],
                       capture_output=True, text=True)
    if r.returncode != 0:
        print("LINK FAILED")
        print(r.stderr[:4000])
        return 1

    print("built:", OUT, "stubs:", len(need))
    return 0


if __name__ == "__main__":
    sys.exit(main())
