#!/usr/bin/env python3
"""
Generate the host stubs for the symbols the application needs from the
prebuilt Zigbee stack (libSDK.a is ARM code and cannot be linked on the host).

Every stub keeps the EXACT prototype taken from the SDK headers, so the
application is compiled and linked against the same declarations the firmware
uses. The bodies are inert; the ones that carry meaning for the flow under
test are implemented in flow_model.c instead and are excluded here.
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
# The tree of the firmware this harness belongs to, and the directory of the
# harness itself. Both are derived from the location of this script, so the
# harness can be copied to another tree without editing it.
TREE = os.path.abspath(os.path.join(HERE, "..", ".."))
OUT = HERE

# the symbols whose behaviour the flow model owns
MODEL_OWNED = set("""
zps_eAplZdoLeaveNetwork zps_eAplAfSendKeepAlive zps_vDefaultStack
zps_vSaveAllZpsRecords zps_bAplAfSetEndDeviceTimeout zps_eAplAibSetApsUseExtendedPanId
zps_pvAplZdoGetNwkHandle zps_u8GetLocalScanDuration zps_psAplAibGetAib
ZPS_eAplAfInit ZPS_vSetKeys ZPS_vNwkNibSetLeaveAllowed ZPS_vNwkNibSetLeaveRejoin
ZPS_u16NwkNibGetNwkAddr ZPS_u64NwkNibGetExtAddr ZPS_u16NwkNibFindNwkAddr
ZPS_u64NwkNibFindExtAddr ZPS_u64NwkNibGetEpid ZPS_bNwkNibAddrMapAddEntry
ZPS_vNwkGetPermitJoiningStatus ZPS_bAplDoesDeviceSupportFragmentation
ZPS_u8NwkManagerState ZPS_psNwkNibGetHandle ZPS_pvNwkGetHandle
PDM_eInitialise PDM_eSaveRecordData PDM_eReadDataFromRecord PDM_vDeleteDataRecord
PDM_vDeleteAllDataRecords
vAHI_SwReset vAHI_DioSetOutput vAHI_DioSetDirection vAHI_DioSetPullup
u32AHI_DioReadInput u32AHI_DioWakeStatus vAHI_DioWakeEdge vAHI_DioWakeEnable
vAHI_AdcEnable vAHI_AdcDisable vAHI_AdcStartSample u16AHI_AdcRead bAHI_AdcPoll
PWRM_vInit ZPS_vExtendedStatusSetCallback
zps_eAplAfUnicastDataReq zps_eAplAfBoundDataReq zps_eAplAfGroupDataReq
pwrm_vRegisterWakeupCallback pwrm_vRegisterPreSleepCallback PWRM_eScheduleActivity
PWRM_vManagePower PWRM_vWakeInterruptCallback
vAHI_ApConfigure bAHI_APRegulatorEnabled bAHI_GetClkSource bAHI_SetClockRate
vAHI_WatchdogRestart vAHI_UartDisable vMAC_RestoreSettings
pdum_vAPduInit pdum_vNPduInit
""".split())

# the symbols the firmware itself provides. app_main.c is part of the host
# build, so these must not be stubbed: a stub would be a second definition.
FIRMWARE_OWNED = set("""
APP_bConsumeTimerWakeUp APP_vOnWakeTimer1
""".split())

# data symbols (not functions) with their type.
#
# The APDU pools are NOT here: flow_pdum.c defines them, exactly as the
# firmware does (pdum_gen.c declares them, pdum_apdu.S places them).
DATA = {
    "zps_g_pvApl": "const void *",
    "zps_msgMcpsDcfm": "tszQueue",
    "zps_msgMcpsDcfmInd": "tszQueue",
    "zps_msgMlmeDcfmInd": "tszQueue",
    "zps_TimeEvents": "tszQueue",
    "psAplDefaultDistributedAPSLinkKey": "ZPS_tsAplApsKeyDescriptorEntry *",
    "psAplDefaultGlobalAPSLinkKey": "ZPS_tsAplApsKeyDescriptorEntry *",
    "sTLCertKey": "tsReg128",
}

# libc symbols the fortified SDK headers reference.
#
# The host C library provides them, so they must NOT be stubbed: on macOS
# the fortified headers turn bzero, memcpy and memset into macros, and a
# stub would collide with them.
LIBC = {
    "memcpy_chk": "void *memcpy_chk(void *dst, const void *src, size_t len, size_t dstlen)",
    "memset_chk": "void *memset_chk(void *dst, int c, size_t len, size_t dstlen)",
    "strncpy_chk": "char *strncpy_chk(char *dst, const char *src, size_t len, size_t dstlen)",
    "stack_chk_fail": "void stack_chk_fail(void)",
    "stack_chk_guard": "uintptr_t stack_chk_guard",
}

def owned_symbols():
    """The symbols the model and the host PDUM already define.

    A generated stub for one of them would be a duplicate definition at link
    time, and would silently replace the modelled behaviour.
    """
    owned = set()
    here = os.path.dirname(os.path.abspath(__file__))
    for f in ("flow_model.c", "flow_pdum.c"):
        p = os.path.join(here, f)
        if not os.path.exists(p):
            continue
        txt = open(p, errors="ignore").read()
        # function definitions: "name(...) {"
        for m in re.finditer(r"\b(\w+)\s*\([^;{()]*\)\s*\{", txt):
            owned.add(m.group(1))
        # data definitions: "type name;" / "type name = ...;"
        for m in re.finditer(r"^[^\n;()]*?\b(\w+)\s*(?:\[[^\]]*\])?\s*(?:=[^;]*)?;",
                             txt, re.M):
            owned.add(m.group(1))
    return owned


OWNED = owned_symbols()

# The prototypes whose return type stands on a line of its own: the pattern
# of find_decl cannot see them, so they are written out here.
EXTRA_STUBS = {
    "ZPS_vNwkNibClearDiscoveryNT": "void ZPS_vNwkNibClearDiscoveryNT(void *pvNwk) { }",
    "ZPS_vNwkNibSetChannel": "void ZPS_vNwkNibSetChannel(void *pvNwk, uint8 u8Channel) { }",
    # Owned by the model: the device is an end device.
    "zps_eAplZdoGetDeviceType": "",
    "zps_bAplZdoTrustCenterGetDevicePermissions": "ZPS_teStatus zps_bAplZdoTrustCenterGetDevicePermissions(void *pvApl, uint64 u64, ZPS_teDevicePermissions *ps) { (void)pvApl; (void)u64; (void)ps; return ZPS_E_SUCCESS; }",
    "zps_eAplAfInterPanDataReq": "ZPS_teStatus zps_eAplAfInterPanDataReq(void *pvApl, PDUM_thAPduInstance hAPduInst, uint32 u32ClId_ProfId, ZPS_tsInterPanAddress *psDstAddr, uint8 u8Handle) { (void)pvApl; (void)hAPduInst; (void)u32ClId_ProfId; (void)psDstAddr; (void)u8Handle; return ZPS_E_SUCCESS; }",
    "zps_eAplZdoRejoinNetwork": "ZPS_teStatus zps_eAplZdoRejoinNetwork(void *pvApl, bool_t bRejoinSameNwk, bool_t bRejoinWithScanning) { (void)pvApl; (void)bRejoinSameNwk; (void)bRejoinWithScanning; return ZPS_E_SUCCESS; }",
    "zps_eAplZdoRemoveLinkKey": "ZPS_teStatus zps_eAplZdoRemoveLinkKey(void *pvApl, uint64 u64KeyIndex) { (void)pvApl; (void)u64KeyIndex; return ZPS_E_SUCCESS; }",
    "zps_eAplZdoRequestKeyReq": "ZPS_teStatus zps_eAplZdoRequestKeyReq(void *pvApl, uint8 u8KeyType, uint64 u64KeyIndex) { (void)pvApl; (void)u8KeyType; (void)u64KeyIndex; return ZPS_E_SUCCESS; }",
}

# The libc functions the host C library provides. They are listed here so
# that they are skipped instead of being stubbed.
HOST_PROVIDED = set("""
bzero memcpy memset memcmp strlen
""".split())


def headers():
    for root, dirs, files in os.walk(TREE + "/sdk"):
        for f in files:
            if f.endswith(".h"):
                yield os.path.join(root, f)
    for root, dirs, files in os.walk(TREE + "/build/firmwares"):
        for f in files:
            if f.endswith(".h"):
                yield os.path.join(root, f)
    for root, dirs, files in os.walk(TREE + "/firmwares"):
        for f in files:
            if f.endswith(".h"):
                yield os.path.join(root, f)


def find_decl(name, hdrs):
    """Return the declaration text of `name` as it appears in the headers.

    The SDK headers declare a public function twice: once as the private
    prototype with the full parameter list, and once as an inline wrapper
    whose BODY calls the private one. Only the prototype is a declaration;
    the body of the wrapper is not, and copying it into a stub produces a
    file that does not compile.

    A candidate is rejected when the text in front of the function name
    contains "return" - that is what distinguishes the body of an inline
    wrapper from a prototype. Among the surviving candidates the longest
    one wins, because the private prototype carries the full parameter
    list while the short public declaration carries the short one.
    """
    pat = re.compile(
        r"((?:^|\n)[ \t]*)((?:PUBLIC|PRIVATE|extern|inline|static|const|volatile|\s)*"
        r"[A-Za-z_][A-Za-z0-9_ \t\*\n]*?\b" + re.escape(name) + r"\s*\([^;{}]*\))\s*;")
    best = None
    for h in hdrs:
        try:
            txt = open(h, errors="ignore").read()
        except OSError:
            continue
        for m in pat.finditer(txt):
            decl = m.group(2)
            # The body of an inline wrapper, not a declaration.
            head = decl[:decl.find(name)]
            if "return" in head:
                continue
            # A declaration whose type stands on a line of its own is fine,
            # but the name must not be part of a longer expression.
            if not re.search(r"[A-Za-z0-9_]\s*$", head.rstrip()):
                continue
            if best is None or len(decl) > len(best):
                best = decl
        if best is not None and "PUBLIC" in best:
            return best, h
    return best, None
def clean(decl):
    d = decl.strip()
    d = re.sub(r"^(?:PUBLIC|PRIVATE|extern|inline|static)\s+", "", d)
    d = re.sub(r"\s+", " ", d)
    d = re.sub(r"\s*;$", "", d)
    return d


def ret_of(decl, name):
    i = decl.find(name)
    return decl[:i].strip()


def body_for(ret):
    r = ret.strip()
    if r == "void":
        return "{ }"
    if "*" in r:
        return "{ return NULL; }"
    if r in ("bool", "bool_t"):
        return "{ return FALSE; }"
    if r == "uint8":
        return "{ return 0; }"
    if r in ("uint16", "uint32", "uint64", "int", "int8", "int16", "int32"):
        return "{ return 0; }"
    return "{ return 0; }"


def main():
    missing = json.load(open(OUT + "/missing.json"))["missing"]
    hdrs = list(headers())
    body = []
    body.append("/*")
    body.append(" * Generated by gen_stubs.py - do not edit.")
    body.append(" *")
    body.append(" * The Zigbee stack is shipped as an ARM static library, so the")
    body.append(" * application cannot be linked against it on the host. These")
    body.append(" * stubs carry the exact SDK prototypes; the behaviour that")
    body.append(" * matters for the reset/join flow lives in flow_model.c.")
    body.append(" */")
    body.append("")
    body.append('#include <jendefs.h>')
    for h in ["zps_apl_af.h", "zps_apl_zdo.h", "zps_apl_aib.h", "zps_nwk_nib.h",
              "zcl.h", "zcl_customcommand.h", "OnOff.h", "MultistateInputBasic.h",
              "Groups.h", "Basic.h", "PowerConfiguration.h", "Identify.h",
              "PDM.h", "ZQueue.h", "ZTimer.h", "AppHardwareApi.h", "pwrm.h",
              "pdum_gen.h", "bdb_api.h",
              # the types of the application: the stubs carry the
              # prototypes of the application functions, and they use the
              # enumerations of the application
              "app_button_actions.h", "app_events.h", "app_polling.h",
              "app_battery.h", "app_node.h", "app_buttons.h", "app_main.h",
              "app_reporting.h", "device_config.h",
              # the ZCL heap header: it holds the type of the report
              # records, which the prototypes of the ZCL use
              "zcl_heap.h",
              # the configuration cluster of the application
              "ConfigurationCluster.h", "app_basic_endpoint.h"]:
        body.append('#include "%s"' % h)
    body.append("")
    body.append('#include <stddef.h>')
    body.append('#include "flow_model.h"')
    body.append("")

    unresolved = []
    for name in sorted(missing):
        if name in MODEL_OWNED:
            continue
        if name in FIRMWARE_OWNED:
            continue
        if name in HOST_PROVIDED:
            continue
        if name in DATA:
            body.append("%s %s;" % (DATA[name], name))
            body.append("")
            continue
        if name in LIBC:
            body.append(LIBC[name] + ";")
            body.append("")
            continue
        if name in OWNED:
            continue
        if name in EXTRA_STUBS:
            body.append(EXTRA_STUBS[name])
            body.append("")
            continue
        decl, _h = find_decl(name, hdrs)
        # The body of an inline wrapper is not a declaration.
        if decl is not None and decl.lstrip().startswith("return "):
            decl = None
        if decl is None:
            unresolved.append(name)
            continue
        d = clean(decl)
        ret = ret_of(d, name)
        body.append("%s %s" % (d, body_for(ret)))
        body.append("")

    with open(OUT + "/flow_stubs.c", "w") as f:
        f.write("\n".join(body))
    print("stubs written:", OUT + "/flow_stubs.c")
    if unresolved:
        print("UNRESOLVED (%d): %s" % (len(unresolved), " ".join(unresolved)))
        json.dump(unresolved, open(OUT + "/unresolved.json", "w"))


if __name__ == "__main__":
    main()
