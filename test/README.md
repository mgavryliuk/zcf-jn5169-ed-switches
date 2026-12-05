# Host test harness

The firmware of this repository can be built and exercised on a normal
computer, without the chip and without a radio. That is what this directory
is for: it runs the **real** application sources against a model of the
Zigbee stack, so the behaviour of the device can be checked on the desk.

Two tests live here:

| Test | What it covers | Entry point |
|------|----------------|-------------|
| Flow matrix | The life cycle of the device: joining, waking up, reporting, resetting the network | `flow/run_matrix.py` |
| Button scanner | The two buttons: press, long press, multi click, side button | `build_buttons.py` |

## What is real and what is modelled

Real:

  - every application source of the firmware (`app_node.c`, `app_events.c`,
    `app_init.c`, `app_buttons.c`, `app_battery.c`, `app_main.c`, ...)
  - the ZCL core and the cluster implementations of the SDK
  - the BDB (join and network steering)
  - the ZQueue and the ZTimer

Modelled (`flow/flow_model.c`, `flow/flow_stubs.c`, `flow/flow_pdum.c`):

  - the Zigbee stack itself (`libSDK.a` is ARM code, it cannot be linked on
    a host)
  - the PDM (the EEPROM of the device)
  - the hardware

Two host ports are needed:

  - `jendefs.h`: `INLINE` becomes `static inline`, because the SDK uses
    `extern inline` for GCC < 5 and the host compiler would emit the body
    into every translation unit.
  - `zcl.c` / `zcl_heap.c`: the ZCL heap bounds are held in `uint32` fields,
    which is fine on the 32-bit target but truncates a 64-bit host address.

The patched copies of those files are in `flow/hostsrc` and `flow/hostshim`.

## Running

The firmware has to be built first: the harness compiles
`build/firmwares/zps_gen.c` and `build/firmwares/pdum_gen.c`, which the
firmware build generates.

```sh
cmake --preset WXKG11LM
cmake --build build --target WXKG11LM.bin
```

Then the flow matrix:

```sh
python3 test/flow/run_matrix.py
```

It prints the state of the device after every step of every scenario and
ends with a summary:

```
checks: 140, failed: 0
```

Every scenario is a list of *lives*. One life is one run of the binary: it
ends when the firmware asks for a software reset, exactly as the chip
restarts on the target. The PDM contents live in a file, so the next life
sees the same records the device would have in its EEPROM, and its static
variables start from zero again, like after a real power cycle.

The button test:

```sh
python3 test/build_buttons.py
./test/test_buttons
```

It ends with `0 failure(s)`.

## Regenerating the stubs

`flow/flow_stubs.c` is generated: it stubs the symbols that the SDK and the
application reference but that nobody in the host build defines. The list of
those symbols is `flow/missing.json`.

```sh
python3 test/flow/recount_missing.py   # recompute missing.json
python3 test/flow/gen_stubs.py         # write flow_stubs.c
```

Getting this wrong is silent: the stubs are generated, the link succeeds,
and the behaviour of the model is replaced by an empty stub. That is how the
BDB scan counter went to zero.

## Layout

```
test/
  build_buttons.py      the button scanner test
  test_buttons.c        the test itself
  stubs/                headers that shadow the SDK headers of the same name
  flow/
    build_flow.py       compiles the harness
    gen_stubs.py        writes flow_stubs.c
    recount_missing.py  recomputes missing.json
    run_matrix.py       runs the scenarios
    flow_model.c        the model of the stack, the PDM and the hardware
    flow_pdum.c         the APDU pools
    flow_stubs.c        generated: the stubs of the missing symbols
    flow_run.c          the driver: one run is one life of the device
    hostsrc/            patched copies of the SDK sources
    hostshim/           patched copies of the SDK headers
    ccflags.json        the compiler flags, with the include paths relative
                        to the root of the repository
```
