#!/usr/bin/env python3
"""
Recompute missing.json for a host harness tree.

missing.json is the list of symbols that need a stub: the ones the SDK
objects and the application objects reference but that nobody in the host
build defines.

The computation must EXCLUDE the symbols that the model (flow_model.c) and
the APDU pools (flow_pdum.c) define - a stub for those would be a second
definition, and the link would fail. It must also exclude the libc
functions the host C library provides.

Getting this wrong is silent: the stubs are generated, the link succeeds,
and the behaviour of the model is replaced by an empty stub. That is how
the BDB scan counter went to zero.
"""
import json
import os
import re
import subprocess
import sys

# The harness directory, derived from the location of this script, so the
# script can be used with any tree.
FLOW = os.path.dirname(os.path.abspath(__file__))

# The libc functions the host C library provides.
LIBC = {
    "atexit", "atoi", "bzero", "exit", "fclose", "fflush", "fopen", "fread",
    "fwrite", "getenv", "malloc", "memcmp", "memcpy", "memset", "printf",
    "strcmp", "strtoul", "stdoutp", "memcpy_chk", "memset_chk",
    "strncpy_chk", "stack_chk_fail", "stack_chk_guard",
}


def objects():
    """Every object of the harness except the generated stubs."""
    out = []
    for root, _dirs, files in os.walk(FLOW + "/obj"):
        for f in files:
            if f.endswith(".o"):
                out.append(os.path.join(root, f))
    for f in ["flow_model.o", "flow_pdum.o", "flow_run.o"]:
        p = FLOW + "/" + f
        if os.path.exists(p):
            out.append(p)
    return out


def defined_in(path):
    """The symbols a C file defines."""
    txt = open(path, errors="ignore").read()
    names = set()
    # function definitions and declarations
    for m in re.finditer(r"\b(\w+)\s*\([^;{()]*\)\s*\{", txt):
        names.add(m.group(1))
    for m in re.finditer(r"\b(\w+)\s*\([^;{()]*\)\s*;", txt):
        names.add(m.group(1))
    # variables
    for m in re.finditer(r"^(?:PUBLIC|PRIVATE|extern|static|const|volatile|\s)*"
                         r"[\w\*\s]+?\b(\w+)\s*(?:\[[^\]]*\])?\s*(?:=|;)", txt, re.M):
        names.add(m.group(1))
    return names


def nm(path, want_undef):
    """The undefined (or defined) symbols of an object file."""
    r = subprocess.run(["nm", path], capture_output=True, text=True)
    out = set()
    for line in r.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2:
            continue
        kind, name = parts[-2], parts[-1].lstrip("_")
        if want_undef and kind == "U":
            out.add(name)
        elif not want_undef and kind in ("T", "D", "B", "R", "C", "S", "W"):
            out.add(name)
    return out


def main():
    objs = objects()
    undef = set()
    defd = set()
    for o in objs:
        undef |= nm(o, True)
        defd |= nm(o, False)

    # What the model and the APDU pools define: those must never be stubbed.
    # They are already in defd, but the list is explicit so that a symbol
    # that the model defines and the objects do not is caught as well.
    owned = set()
    for f in ["flow_model.c", "flow_pdum.c"]:
        p = FLOW + "/" + f
        if os.path.exists(p):
            owned |= defined_in(p)

    # A symbol that one object defines and another one references is NOT
    # missing: it is already in the build. Only the symbols that nothing
    # defines need a stub.
    missing = sorted(x for x in undef
                     if x not in defd and x not in owned and x not in LIBC)

    json.dump({"missing": missing}, open(FLOW + "/missing.json", "w"), indent=1)
    print("missing.json: %d symbols" % len(missing))
    return 0


if __name__ == "__main__":
    sys.exit(main())
