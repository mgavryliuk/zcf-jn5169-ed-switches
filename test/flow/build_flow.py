#!/usr/bin/env python3
"""
Build the host harness for the WXKG11LM reset/join flow.

What is real here:
  - the application sources (app_node.c, app_events.c, app_init.c, ...)
  - the SDK ZCL core and the cluster implementations
  - the SDK BDB
  - the SDK ZQueue and ZTimer

What is modelled (see flow_model.c, flow_stubs.c, flow_pdum.c):
  - the Zigbee stack (libSDK.a is ARM code and cannot be linked)
  - the PDM
  - the hardware

Two host ports are needed:
  - jendefs.h: "INLINE" becomes "static inline", because the SDK uses
    "extern inline" for GCC < 5 and the host compiler would emit the body
    into every translation unit.
  - zcl.c / zcl_heap.c: the ZCL heap bounds are held in uint32 fields, which
    is fine on the 32-bit target but truncates a 64-bit host address.
"""
import json
import os
import subprocess
import sys

# The harness sits in <repo>/test/flow and the firmware it tests is the
# repository itself, so every path is derived from the location of this
# script: the harness can be used with any checkout.
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = HERE
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
TREE = REPO
HOSTSRC = OUT + "/hostsrc"
HOSTSHIM = OUT + "/hostshim"
OBJDIR = OUT + "/obj"


def resolve(flags):
    """The include paths of ccflags.json are relative to the repository root."""
    out = []
    for f in flags:
        if f.startswith("-I"):
            out.append("-I" + os.path.join(REPO, f[2:]))
        else:
            out.append(f)
    return out

# The application sources of the firmware.
APP = [
    "firmwares/common/src/app_node.c",
    "firmwares/common/src/app_events.c",
    "firmwares/common/src/app_init.c",
    "firmwares/common/src/app_buttons.c",
    "firmwares/common/src/app_led.c",
    "firmwares/common/src/app_polling.c",
    "firmwares/common/src/app_battery.c",
    "firmwares/common/src/app_reporting.c",
    "firmwares/common/src/app_on_off_endpoint.c",
    "firmwares/common/src/app_zcl_tick.c",
    "firmwares/common/src/app_resources.c",
    "firmwares/common/src/app_basic_endpoint.c",
    "firmwares/common/src/ConfigurationCluster.c",
    # The main loop and the power manager callbacks. app_main.c holds the
    # wake-up callback, and that is where the battery is measured in the
    # quiet window of the wake-up, so it has to be part of the build: the
    # test drives the real callback, not a reconstruction of it.
    "host_app_main.c",
    # The interrupt handler of the system controller: on the device it is
    # the way the wake timer of the hardware reaches the firmware.
    "firmwares/common/src/isr_system.c",
    "firmwares/WXKG11LM/device_config.c",
]

# The SDK sources that are needed and compile for the host.
SDK = [
    "build/firmwares/pdum_gen.c",
    "sdk/Components/ZigbeeCommon/Source/ZQueue.c",
    "sdk/Components/ZigbeeCommon/Source/ZTimer.c",
    "sdk/Components/BDB/Source/Common/bdb_start.c",
    "sdk/Components/BDB/Source/Common/bdb_fr.c",
    "sdk/Components/BDB/Source/Common/bdb_state_machine.c",
    "sdk/Components/BDB/Source/NwkSteering/bdb_ns.c",
]

# The ZCL core and the clusters: taken from the patched copy in hostsrc.
ZCL_DIRS = ["sdk/Components/ZCIF/Source", "sdk/Components/ZCL/Clusters/General/Source"]


def collect_zcl():
    """The ZCL core comes from the patched copy, the clusters from the tree."""
    out = []
    core = os.path.join(HOSTSRC, "ZCIF")
    for f in sorted(os.listdir(core)):
        if f.endswith(".c") and f != "zcl_heap.c":
            out.append(("ZCIF/" + f, os.path.join(core, f)))
    clus = os.path.join(HOSTSRC, "Source")
    if os.path.isdir(clus):
        for f in sorted(os.listdir(clus)):
            if f.endswith(".c"):
                # The Groups cluster is not part of the firmware any more
                # (see zcl_options.h), so it is not part of the harness
                # either: the harness must mirror the firmware.
                if f.startswith("Groups"):
                    continue
                out.append(("Clusters/" + f, os.path.join(clus, f)))
    return out


def main():
    base = resolve(json.load(open(OUT + "/ccflags.json")))
    os.makedirs(OBJDIR, exist_ok=True)

    jobs = []          # (source path, object path)
    for rel in APP + SDK:
        jobs.append((os.path.join(TREE, rel), os.path.join(OBJDIR, rel.replace("/", "_") + ".o")))
    for rel, patched in collect_zcl():
        flat = rel.split("/")[-1]
        jobs.append((patched, os.path.join(OBJDIR, "zclsrc_" + flat + ".o")))

    # the model and the driver
    for f in ["flow_stubs.c", "flow_model.c", "flow_pdum.c", "flow_run.c"]:
        jobs.append((os.path.join(OUT, f), os.path.join(OUT, f.replace(".c", ".o"))))

    objs = []
    failed = []
    for src, obj in jobs:
        cmd = base[:1] + ["-I" + HOSTSHIM] + base[1:] + ["-c", src, "-o", obj]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            errs = [l for l in r.stderr.splitlines() if "error" in l][:2]
            failed.append((src, errs))
            continue
        objs.append(obj)

    if failed:
        print("COMPILE FAILURES:")
        for s, e in failed:
            print("  ", s.replace(TREE + "/", ""), e)
        return 1

    r = subprocess.run(["cc"] + objs + ["-fsanitize=address,undefined", "-o", OUT + "/flow_run"], capture_output=True, text=True)
    if r.returncode != 0:
        print("LINK FAILED:")
        print(r.stderr[:4000])
        return 1

    print("built:", OUT + "/flow_scenarios", "objects:", len(objs))
    return 0


if __name__ == "__main__":
    sys.exit(main())
