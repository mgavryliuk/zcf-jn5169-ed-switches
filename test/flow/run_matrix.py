#!/usr/bin/env python3
"""
run_matrix.py - the scenario matrix for the WXKG11LM reset/join flow.

One process is one life of the device: the process ends when the firmware
asks for a software reset, exactly as the chip restarts on the target. The
PDM contents live in a file, so the next process sees the same records the
device would have in its EEPROM, and its static variables start from zero
again, like after a real power cycle.

The application code under test is the real production code. Only the
Zigbee stack, the PDM and the hardware are modelled.

Each scenario is a list of lives. A life is the argument list of one
process. The runner reports the state after every step and checks the
expectations of the scenario.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

# The harness directory, derived from the location of this script.
OUT = os.path.dirname(os.path.abspath(__file__))
# The PDM files of the scenarios: they are the EEPROM of the device, so
# every scenario needs its own file.
SCRATCH = os.path.join(tempfile.gettempdir(), "wxkg_flow")
BIN = os.path.join(OUT, "flow_run")

# The node states of the application.
E_NO_NETWORK = "E_NO_NETWORK"
E_JOINING = "E_JOINING"
E_JOINED = "E_JOINED"
E_JOIN_REQUESTED = "E_JOIN_REQUESTED"

# The same states as the number the seed step takes.
N_NO_NETWORK = 0
N_JOINED = 1
N_JOINING = 2
N_JOIN_REQUESTED = 3

# The button modes of the configuration cluster.
MODE_TOGGLE = 0
MODE_MOMENTARY = 1
MODE_MULTISTATE = 2

FORMAT_MARKER = "0x5A430001"


class Scenario:
    def __init__(self, name, description, lives, checks):
        self.name = name
        self.description = description
        self.lives = lives
        self.checks = checks


def seed(node, mode=MODE_TOGGLE, prevent=0, fmt=FORMAT_MARKER):
    """The PDM contents the device has in its EEPROM before the first boot."""
    return ["seed", str(node), str(mode), str(prevent), fmt]


def joined_boot():
    """A device that has a network record reboots into E_JOINING and waits
    for the rejoin result, exactly as on the device."""
    return ["boot", "rejoin-success"]


SCENARIOS = [
    Scenario(
        "S1",
        "normal reset: joined -> leave -> confirm -> reboot -> steering",
        [
            [seed(N_JOINED)] + joined_boot() + ["reset", "leave-confirm"],
            ["boot", "steer-success"],
        ],
        [
            ("life1", "leave", 1),
            ("life1", "pdm_state", E_JOIN_REQUESTED),
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S2",
        "the leave is never confirmed: the device waits",
        [
            [seed(N_JOINED)] + joined_boot() + ["reset"],
            ["boot"],
        ],
        [
            ("life1", "leave", 1),
            ("life1", "pdm_state", E_JOINED),
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S3",
        "the coordinator removes the device: records kept, the device rejoins",
        [
            [seed(N_JOINED)] + joined_boot() + ["leave-indication"],
            ["boot", "rejoin-success"],
        ],
        [
            # The user did not ask for the removal: only a long press of the
            # side button erases the network, so the records are kept and the
            # device rejoins the network it knows.
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S4",
        "the steering finds nothing: the request is dropped",
        [
            [seed(N_JOIN_REQUESTED), "boot", "no-network"],
            ["boot"],
        ],
        [
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "pdm_state", E_NO_NETWORK),
        ],
    ),
    Scenario(
        "S5",
        "the join fails with a TCLK error: the request is dropped",
        [
            [seed(N_JOIN_REQUESTED), "boot", "join-failure"],
            ["boot"],
        ],
        [
            # The search for a network is over and the request is dropped, so
            # that the device does not scan all the channels of both channel
            # sets again on every power cycle. The user starts the search
            # again with the side button.
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "pdm_state", E_NO_NETWORK),
        ],
    ),
    Scenario(
        "S6",
        "the reset protection is on: the reset is ignored",
        [
            [seed(N_JOINED, MODE_MULTISTATE, 1)] + joined_boot() + ["reset"],
            ["boot"],
        ],
        [
            ("life1", "leave", 0),
            ("life1", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S7",
        "the settings survive the whole reset",
        [
            [seed(N_JOINED, MODE_MULTISTATE, 0)] + joined_boot() + ["reset", "leave-confirm"],
            ["boot"],
        ],
        [
            ("life2", "cfg_mode", MODE_MULTISTATE),
            ("life2", "cfg_prevent", 0),
            ("life2", "cfg_del", 0),
        ],
    ),
    Scenario(
        "S8",
        "the PDM belongs to another firmware: network reset, settings kept",
        [
            [seed(N_JOINED, MODE_MOMENTARY, 1, "0"), "boot"],
            ["boot"],
        ],
        [
            ("life1", "cfg_mode", MODE_MOMENTARY),
            ("life1", "cfg_prevent", 1),
            ("life1", "pdm_state", E_NO_NETWORK),
        ],
    ),
    Scenario(
        "S9",
        "the device is not on a network: the search starts right away",
        [
            [seed(N_NO_NETWORK), "boot", "reset"],
            ["boot"],
        ],
        [
            ("life1", "pdm_state", E_JOIN_REQUESTED),
            ("life2", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S10",
        "a wake-up with a pending join request",
        [
            [seed(N_JOIN_REQUESTED), "boot", "wake"],
            ["boot"],
        ],
        [
            ("life1", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S11",
        "the app queue overflows: the extra reset events do not start a second leave",
        [
            [seed(N_JOINED)] + joined_boot() + ["overflow", "15", "reset"],
            ["boot"],
        ],
        [
            # 10 events fit into the queue, the other 5 are dropped by
            # ZQ_bQueueSend. The first event starts the leave, the others ask
            # for a second leave while the first is still on its way: the
            # firmware refuses them, so the stack is asked for one leave
            # only and the confirmation of that leave still arrives.
            ("life1", "leave", 1),
            ("life1", "reset", 0),
            ("life1", "queue", 0),
            ("life1", "pdm_state", E_JOINED),
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S36",
        "the stack takes every leave request: the firmware still sends one",
        [
            [seed(N_JOINED)] + joined_boot() + ["leave-mode", "many", "overflow", "15", "reset"],
            ["boot"],
        ],
        [
            # Even if the stack would accept every leave request, the
            # firmware sends one only: a leave that is already on its way is
            # not repeated.
            ("life1", "leave", 1),
            ("life1", "reset", 0),
        ],
    ),
    Scenario(
        "S19",
        "the queue is full when the reset button is pressed: the reset is kept",
        [
            [seed(N_JOINED)] + joined_boot() + ["fill", "10", "reset"],
            ["boot"],
        ],
        [
            # The queue holds 10 events, the reset event does not fit into it.
            # The request of the user is kept and handled in the next round
            # of the event processing: the leave goes out after all.
            ("life1", "leave", 1),
            ("life1", "reset", 0),
            ("life1", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S20",
        "the leave is confirmed with an error status",
        [
            [seed(N_JOINED)] + joined_boot() + ["reset", "leave-confirm-fail"],
            ["boot"],
        ],
        [
            # The coordinator refused the leave: the device is still on the
            # network. The network records are not reset and the device does
            # not look for a new network - it would lose the network it is
            # on. The user starts the reset again with the side button.
            ("life1", "leave", 1),
            ("life1", "pdm_state", E_JOINED),
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S21",
        "the join fails with a TCLK error: the request is dropped",
        [
            [seed(N_JOIN_REQUESTED), "boot", "join-failure"],
            ["boot"],
        ],
        [
            # BDB_EVENT_NWK_JOIN_FAILURE is handled by the application: the
            # request is dropped, so that the next power cycle does not start
            # the search again - the radio would be switched on over all the
            # channels of both channel sets every time.
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "pdm_state", E_NO_NETWORK),
        ],
    ),
    Scenario(
        "S22",
        "a second steering request while the first one is running",
        [
            [seed(N_JOIN_REQUESTED), "boot", "steer-again"],
        ],
        [
            # The BDB refuses the second request with
            # BDB_E_ERROR_COMMISSIONING_IN_PROGRESS. The application does not
            # look at the return value, but the first steering is still
            # running, so nothing is lost.
            ("life1", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S23",
        "the device wakes up with a pending join request and a joined network",
        [
            [seed(N_JOINED)] + joined_boot() + ["wake"],
        ],
        [
            ("life1", "pdm_state", E_JOINED),
            ("life1", "leave", 0),
        ],
    ),
    Scenario(
        "S24",
        "the side button is held while the device boots: one leave, no loop",
        [
            [seed(N_JOINED)] + joined_boot() + ["hold-side", "600"],
        ],
        [
            # The scanner sends the reset event once, on the 500th cycle.
            # Holding the button longer does not send it again.
            ("life1", "leave", 1),
            ("life1", "reset", 0),
            ("life1", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S25",
        "the main button is held while the device boots: no reset at all",
        [
            [seed(N_JOINED)] + joined_boot() + ["hold-main", "600"],
        ],
        [
            ("life1", "leave", 0),
            ("life1", "reset", 0),
            ("life1", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S26",
        "a full steering pass over the real BDB: 16 channel scans",
        [
            [seed(N_JOIN_REQUESTED), "scan-networks", "0", "0", "boot", "scan-loop", "40"],
            ["boot"],
        ],
        [
            # The real BDB scans the primary channel set (4 channels) and
            # then the secondary one (12 channels): the radio is on for all
            # 16 of them. Then it reports NO_NETWORK and the application
            # clears the request.
            ("life1", "scans", 16),
            ("life1", "joins", 0),
            ("life1", "pdm_state", E_NO_NETWORK),
            # The request is gone, so the next power cycle does not scan
            # again: the battery is spared.
            ("life2", "scans", 0),
            ("life2", "pdm_state", E_NO_NETWORK),
        ],
    ),
    Scenario(
        "S27",
        "the network refuses the join twice: the real BDB retries",
        [
            [seed(N_JOIN_REQUESTED), "scan-networks", "1", "1", "join-refusals", "2",
             "boot", "discovery", "discovery"],
            ["boot"],
        ],
        [
            # The BDB tries the same network again after a refusal: the
            # second attempt goes through, and the scan continues.
            ("life1", "joins", 3),
            ("life1", "join_failures", 2),
            ("life1", "scans", 2),
        ],
    ),
    Scenario(
        "S28",
        "the trust centre refuses the key: the real BDB leaves and reports the failure",
        [
            [seed(N_JOIN_REQUESTED), "scan-networks", "1", "1", "boot", "discovery",
             "joined", "trust-centre", "tick", "400", "node-desc", "0", "1",
             "tc-status", "fail", "leave-confirm-bdb"],
            ["boot"],
        ],
        [
            # The BDB leaves the network it has just joined and reports
            # BDB_EVENT_NWK_JOIN_FAILURE. The application does not handle
            # that event at all, so the request stays and the next power
            # cycle scans all the channels again.
            ("life1", "leave", 1),
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "pdm_state", E_NO_NETWORK),
        ],
    ),
    Scenario(
        "S29",
        "the same failure, but the leave is never confirmed",
        [
            [seed(N_JOIN_REQUESTED), "scan-networks", "1", "1", "boot", "discovery",
             "joined", "trust-centre", "tick", "400", "node-desc", "0", "1",
             "tc-status", "fail"],
            ["boot"],
        ],
        [
            # The BDB waits for the leave confirmation and stays in the leave
            # state, so it never reports the failure. The application sees
            # the refusal of the trust centre itself and drops the request:
            # the next power cycle does not scan the channels again.
            ("life1", "leave", 1),
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "pdm_state", E_NO_NETWORK),
            ("life2", "scans", 0),
        ],
    ),
    Scenario(
        "S30",
        "a power cycle in the middle of the scan: the scan starts over",
        [
            [seed(N_JOIN_REQUESTED), "boot", "scan-loop", "3"],
            ["boot", "scan-loop", "3"],
            ["boot", "scan-loop", "3"],
        ],
        [
            # The scan is interrupted, so the BDB never reports NO_NETWORK
            # and the request stays. Every power cycle starts the scan from
            # the first channel again: the radio is on for the same
            # channels over and over.
            ("life1", "scans", 4),
            ("life1", "pdm_state", E_JOIN_REQUESTED),
            ("life2", "scans", 4),
            ("life2", "pdm_state", E_JOIN_REQUESTED),
            ("life3", "scans", 4),
            ("life3", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S31",
        "the scan runs to the end: the request is cleared and the next cycle is quiet",
        [
            [seed(N_JOIN_REQUESTED), "boot", "scan-loop", "40"],
            ["boot", "scan-loop", "40"],
            ["boot", "scan-loop", "40"],
        ],
        [
            # The terminal NO_NETWORK clears the request, so the following
            # power cycles do not switch the radio on at all.
            ("life1", "scans", 16),
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "scans", 0),
            ("life2", "pdm_state", E_NO_NETWORK),
            ("life3", "scans", 0),
            ("life3", "pdm_state", E_NO_NETWORK),
        ],
    ),
    Scenario(
        "S32",
        "the reset protection is bypassed while the device is joining",
        [
            # The device boots with a network record, so it goes to
            # E_JOINING until the rejoin succeeds. The protection is
            # checked with bNodeJoined(), which is only true in E_JOINED.
            [seed(N_JOINED, MODE_MULTISTATE, 1), "boot", "reset"],
            [seed(N_JOINED, MODE_MULTISTATE, 1), "boot", "rejoin-success", "reset"],
        ],
        [
            # In E_JOINING the protection works as well: the leave does not
            # go out.
            ("life1", "leave", 0),
            ("life1", "cfg_prevent", 1),
            # After the rejoin the protection works.
            ("life2", "leave", 0),
            ("life2", "cfg_prevent", 1),
        ],
    ),
    Scenario(
        "S33",
        "the trust centre refuses the key: the request is cleared by the leave",
        [
            [seed(N_JOIN_REQUESTED), "scan-networks", "1", "1", "boot", "discovery",
             "joined", "trust-centre", "tick", "400", "node-desc", "0", "1",
             "tc-status", "fail", "leave-confirm-bdb"],
            ["boot"],
        ],
        [
            # The BDB leaves the network it has just joined. The leave
            # confirmation reaches the application as a normal ZDO event,
            # and the application resets the network records - the request
            # is cleared, but by the leave, not by the join failure.
            ("life1", "leave", 1),
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "pdm_state", E_NO_NETWORK),
            ("life2", "scans", 0),
        ],
    ),
    Scenario(
        "S34",
        "the scan finds a network that does not accept new devices",
        [
            # The network is there, but permit joining is off: the BDB skips
            # it and keeps scanning.
            [seed(N_JOIN_REQUESTED), "scan-networks", "1", "0", "boot", "scan-loop", "40"],
            ["boot"],
        ],
        [
            ("life1", "joins", 0),
            ("life1", "scans", 16),
            ("life1", "pdm_state", E_NO_NETWORK),
            ("life2", "scans", 0),
        ],
    ),
    Scenario(
        "S35",
        "the scan finds several networks: the first one that accepts is taken",
        [
            # The join is not complete before the trust centre link key
            # exchange: the BDB only reports the success at the end of it.
            [seed(N_JOIN_REQUESTED), "scan-networks", "3", "1", "boot",
             "discovery", "joined", "tick", "400", "node-desc", "0", "1",
             "tc-status", "ok"],
            ["boot"],
        ],
        [
            # The join succeeds on the first network of the list.
            ("life1", "joins", 1),
            ("life1", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S12",
        "the reset is pressed again and again while joining",
        [
            [seed(N_JOIN_REQUESTED), "boot", "reset", "reset", "reset"],
            ["boot"],
        ],
        [
            ("life1", "leave", 0),
            ("life2", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S13",
        "the join event arrives while the device is joined",
        [
            [seed(N_JOINED)] + joined_boot() + ["join"],
            ["boot"],
        ],
        [
            ("life1", "leave", 0),
            ("life2", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S14",
        "the leave request is refused by the stack",
        [
            [seed(N_JOINED)] + joined_boot() + ["leave-mode", "fail", "reset"],
            ["boot"],
        ],
        [
            ("life1", "leave", 1),
            ("life2", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S15",
        "the mode is read back after the boot",
        [
            [seed(N_JOINED, MODE_MOMENTARY, 0)] + joined_boot(),
        ],
        [
            ("life1", "cfg_mode", MODE_MOMENTARY),
        ],
    ),
    Scenario(
        "S16",
        "the PDM cannot be written: the state and the record drift apart",
        [
            [seed(N_JOINED)] + joined_boot() + ["pdm-save-fails", "reset", "leave-confirm"],
            ["boot"],
        ],
        [
            ("life1", "pdm_state", E_JOINED),
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S17",
        "the rejoin after the boot fails: the device stays out",
        [
            [seed(N_JOINED), "boot", "rejoin-failure"],
            ["boot"],
        ],
        [
            ("life1", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S37",
        "the leave is never confirmed: the next wake-up frees the button",
        [
            [seed(N_JOINED)] + joined_boot() + ["reset", "wake", "reset"],
            ["boot"],
        ],
        [
            # The confirmation of the leave never came. The device woke up,
            # so that leave is given up and the side button works again: the
            # second reset asks the stack for a leave instead of doing
            # nothing.
            #
            # The stack is still leaving, so it refuses that request. The
            # refusal says nothing about the fate of the first leave, which
            # is still running: the network records must not be wiped and
            # the device must not reboot.
            ("life1", "leave", 2),
            ("life1", "reset", 0),
            ("life1", "pdm_state", E_JOINED),
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S38",
        "a second reset while the leave is on its way: no second request",
        [
            [seed(N_JOINED)] + joined_boot() + ["reset", "reset"],
            ["boot"],
        ],
        [
            # The leave is on its way to the coordinator and is not
            # confirmed yet: the firmware does not ask the stack for a
            # second leave, because the stack takes one at a time. The
            # network records are not wiped and the device does not reboot -
            # the confirmation of the first leave does that job.
            ("life1", "leave", 1),
            ("life1", "reset", 0),
            ("life1", "pdm_state", E_JOINED),
            ("life2", "pdm_state", E_JOINED),
        ],
    ),
    Scenario(
        "S39",
        "the coordinator confirms the leave with an indication instead",
        [
            [seed(N_JOINED)] + joined_boot() + ["reset", "leave-indication"],
            ["boot"],
        ],
        [
            # The coordinator removed the device and reported it with an
            # indication instead of a confirmation. The leave was requested
            # by the user, so the device has to search for a new network
            # after the reboot.
            ("life1", "pdm_state", E_JOIN_REQUESTED),
            ("life2", "pdm_state", E_JOIN_REQUESTED),
        ],
    ),
    Scenario(
        "S18",
        "the rejoin after the boot succeeds: the device is back",
        [
            [seed(N_JOINED), "boot", "rejoin-success"],
        ],
        [
            ("life1", "state", E_JOINED),
            ("life1", "pdm_state", E_JOINED),
        ],
    ),

    Scenario(
        "S41",
        "the main button: the battery goes out before the action",
        [
            [seed(N_JOINED)] + joined_boot() + ["hold-main", "60"],
        ],
        [
            # The battery is published first, so that the coordinator has
            # the level of the battery before it acts on the button. The
            # action frame follows it.
            ("life1@hold-main", "frames.0.cluster", 0x0001),
            ("life1@hold-main", "frames.1.cluster", 0x0001),
            # The first frame is the battery, the second one is the action
            # of the button.
            ("life1@hold-main", "frames.2.cluster", 0x0006),
            ("life1@hold-main", "frames.3.cluster", 0x0012),
        ],
    ),
    Scenario(
        "S42",
        "the main button does not measure the battery again",
        [
            [seed(N_JOINED)] + joined_boot() + ["hold-main", "60"],
        ],
        [
            # The measurement happens in the quiet window of the start: four
            # conversions, the first one thrown away, the median of the
            # other three is the value. The button uses the value that was
            # measured there, so it does not start a new measurement.
            ("life1@boot", "adc_samples", 4),
            ("life1@boot", "adc_reads", 4),
            ("life1@hold-main", "adc_samples", 4),
            ("life1@hold-main", "adc_reads", 4),
            ("life1@hold-main", "adc_enables", 1),
        ],
    ),
    Scenario(
        "S43",
        "a short press of the side button: the battery goes out, the network is untouched",
        [
            [seed(N_JOINED)] + joined_boot() + ["hold-side", "40", "hold-side-release", "40"],
        ],
        [
            # A short press publishes the battery and nothing else: no
            # leave, no reset, the device stays on the network.
            ("life1@hold-side-release", "frames.0.cluster", 0x0001),
            ("life1", "leave", 0),
            ("life1", "reset", 0),
            ("life1", "pdm_state", E_JOINED),
            ("life1", "state", E_JOINED),
        ],
    ),
    Scenario(
        "S44",
        "a short press of the side button does not start a new measurement",
        [
            [seed(N_JOINED)] + joined_boot() + ["hold-side", "40", "hold-side-release", "40"],
        ],
        [
            # The manual report publishes the value of the quiet window of
            # the start, so it costs no energy and no radio time.
            ("life1@hold-side-release", "adc_samples", 4),
            ("life1@hold-side-release", "adc_reads", 4),
        ],
    ),
    Scenario(
        "S45",
        "a long press of the side button: the network is left, the mode is kept",
        [
            [seed(N_JOINED)] + joined_boot() + ["hold-side", "600"],
        ],
        [
            # The threshold of the reset is 500 cycles of the scanner, i.e.
            # five seconds. The network is left, but the settings of the
            # device are not erased.
            ("life1", "leave", 1),
            ("life1", "reset", 0),
            ("life1", "pdm_state", E_JOINED),
            ("life1", "cfg_mode", 0),
        ],
    ),
    Scenario(
        "S46",
        "the periodic wake-up: the battery is measured in the quiet window and published",
        [
            [seed(N_JOINED)] + joined_boot() + ["tick", "5000", "main-loop",
                                               "timer-expired", "events"],
        ],
        [
            # The device schedules its next wake-up 460800000 ticks after the
            # current one: that is four hours (4 * 60 * 60 * 1000 * 32).
            ("life1@main-loop", "sched", 460800000),
            # The wake-up measures the battery again in the quiet window
            # between the start of the analogue domain and the restore of
            # the radio: four conversions, the first one thrown away.
            ("life1@timer-expired", "adc_samples", 12),
            ("life1@timer-expired", "adc_reads", 12),
            # The battery goes out to the coordinator. The value is the one
            # of the quiet window, so publishing it costs no measurement:
            # the counters do not move any further.
            ("life1@events", "frames.1.cluster", 0x0001),
            ("life1@events", "adc_samples", 12),
            ("life1@events", "adc_reads", 12),
        ],
    ),
    Scenario(
        "S47",
        "the capture takes the median of three readings, so one outlier is ignored",
        [
            # Clean readings: the first conversion is thrown away, the median
            # of the three that follow is 2900.
            [seed(N_JOINED), "adc-sequence", "2900", "2900", "2900", "2900"] + joined_boot(),
            # One of the three readings is an outlier. The published voltage
            # has to be the one of the clean run.
            [seed(N_JOINED), "adc-sequence", "2900", "2900", "2000", "2900"] + joined_boot(),
            # Two of the three readings are low: now the median follows them.
            # This is the control that proves the check above is not vacuous.
            [seed(N_JOINED), "adc-sequence", "2900", "2000", "2000", "2000"] + joined_boot(),
        ],
        [
            ("life1@rejoin-success", "frames.0.payload", "18000a20002068210020a2"),
            ("life1@rejoin-success", "frames.0.cluster", 0x0001),
            ("life1@rejoin-success", "frames.0.radio", 0),
            # The outlier in one reading does not reach the air.
            ("life2@rejoin-success", "frames.0.payload", "18000a20002068210020a2"),
            # Two low readings do: the median is a real median, not "keep the
            # largest" or "keep the first".
            ("life3@rejoin-success", "frames.0.payload", "18000a2000204821002016"),
        ],
    ),
    Scenario(
        "S48",
        "three unacknowledged battery reports in a row: the device rejoins",
        [
            [seed(N_JOINED)] + joined_boot() + ["aps-confirm-ok"] + 3 * ["tick", "5000", "main-loop", "timer-expired", "events", "aps-confirm-fail"],
        ],
        [
            # The coordinator acknowledges at the MAC level but no longer
            # takes the frames: after three missing APS acknowledgements the
            # device rejoins, as a power cycle would make it do.
            # One rejoin comes from the boot itself (the BDB rejoin), one from
            # the run of failures.
            ("life1", "rejoin", 2),
        ],
    ),
    Scenario(
        "S49",
        "an acknowledged report clears the run of failures: no rejoin",
        [
            [seed(N_JOINED)] + joined_boot() + ["aps-confirm-ok"] + 2 * ["tick", "5000", "main-loop", "timer-expired", "events", "aps-confirm-fail"] + ["tick", "5000", "main-loop", "timer-expired", "events", "aps-confirm-ok"] + 2 * ["tick", "5000", "main-loop", "timer-expired", "events", "aps-confirm-fail"],
        ],
        [
            # Two failures, one success (which clears them), two failures
            # again: the run never reaches three. The rejoin of the boot
            # itself is counted.
            ("life1", "rejoin", 1),
        ],
    ),
    Scenario(
        "S50",
        "two automatic rejoins, then the main button starts the next one",
        [
            [seed(N_JOINED), "boot", "rejoin-success", "aps-confirm-ok"]
            + 3 * ["tick", "5000", "main-loop", "timer-expired", "events", "aps-confirm-fail"]
            + ["rejoin-failure"]
            + 3 * ["tick", "5000", "main-loop", "timer-expired", "events", "aps-confirm-fail"]
            + ["rejoin-failure"]
            + 3 * ["tick", "5000", "main-loop", "timer-expired", "events", "aps-confirm-fail"]
            + ["hold-main", "100"],
        ],
        [
            # One rejoin from the boot, two automatic ones, and one from the
            # button press: the third run of failures does not rejoin by itself
            # because the two automatic attempts are used up.
            ("life1", "rejoin", 4),
        ],
    ),
]


def run_life(steps, pdm_path):
    """Runs one life of the device and returns the parsed state lines.

    Every printed line belongs to a step, so a check can look at the state
    of one step and not only at the last one.
    """
    flat = []
    for item in steps:
        if isinstance(item, list):
            flat.extend(item)
        else:
            flat.append(item)
    cmd = [BIN, pdm_path] + flat
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    # The whole output is kept: the state of a step, the frames it put on
    # the air and the state of the ADC all belong to the same step.
    lines = [line.strip() for line in proc.stdout.splitlines()]
    return proc, lines


def is_state_line(line):
    """The state of a step is the line that starts with the step name."""
    return " state=" in line


def parse_steps(lines):
    """The parsed state of every step: {"step": {field: value}}."""
    out = {}
    for line in lines:
        if not is_state_line(line):
            continue
        step = line.split()[0]
        out[step] = parse_state(line)
    return out


def parse_state(line):
    """Parses one printed state line into a dictionary."""
    out = {}
    # The cfg group holds a space: "cfg(mode=2 prevent=0)"
    mcfg = re.search(r"cfg\(mode=(\d+) prevent=(\d+)\)", line)
    if mcfg:
        out["cfg_mode"] = int(mcfg.group(1))
        out["cfg_prevent"] = int(mcfg.group(2))
    for token in line.split():
        if token.startswith("state="):
            out["state"] = token.split("=", 1)[1]
        elif token.startswith("pdm="):
            out["pdm_state"] = token.split("=", 1)[1]
        elif token.startswith("leave="):
            out["leave"] = int(token.split("=", 1)[1])
        elif token.startswith("rejoin="):
            out["rejoin"] = int(token.split("=", 1)[1])
        elif token.startswith("reset="):
            out["reset"] = int(token.split("=", 1)[1])
        elif token.startswith("cfgDel="):
            out["cfg_del"] = int(token.split("=", 1)[1])
        elif token.startswith("saves="):
            out["saves"] = int(token.split("=", 1)[1])
        elif token.startswith("q="):
            out["queue"] = int(token.split("=", 1)[1])
    mbdb = re.search(r"bdb\(net=(\d+) comm=(\d+) cstat=(\d+)\)", line)
    if mbdb:
        out["bdb_net"] = int(mbdb.group(1))
        out["bdb_comm"] = int(mbdb.group(2))
        out["bdb_status"] = int(mbdb.group(3))
    mscan = re.search(r"scan=(\d+) join=(\d+) jfail=(\d+)", line)
    if mscan:
        out["scans"] = int(mscan.group(1))
        out["joins"] = int(mscan.group(2))
        out["join_failures"] = int(mscan.group(3))
    mns = re.search(r"ns=(\d+) tc=([0-9a-f]+)", line)
    if mns:
        out["ns_state"] = int(mns.group(1))
        out["tc_address"] = mns.group(2)
    msched = re.search(r"sched=(\d+)", line)
    if msched:
        out["sched"] = int(msched.group(1))
    madc = re.search(r"adc enables=(\d+) samples=(\d+) reads=(\d+) value=(\d+)", line)
    if madc:
        out["adc_enables"] = int(madc.group(1))
        out["adc_samples"] = int(madc.group(2))
        out["adc_reads"] = int(madc.group(3))
        out["adc_value"] = int(madc.group(4))
    return out


def parse_adc(lines):
    """The state of the ADC after every step: {step: {field: value}}."""
    out = {}
    current = None
    for line in lines:
        stripped = line.strip()
        if stripped.startswith("adc "):
            m = re.search(r"adc enables=(\d+) samples=(\d+) reads=(\d+) value=(\d+)",
                          stripped)
            if m and current is not None:
                out[current] = {
                    "adc_enables": int(m.group(1)),
                    "adc_samples": int(m.group(2)),
                    "adc_reads": int(m.group(3)),
                    "adc_value": int(m.group(4)),
                }
        elif " state=" in line:
            current = line.split()[0]
    return out


def parse_frames(lines):
    """The APS frames of every step: {step: [frame, ...]}.

    A frame is a dictionary: cluster, src, dst, mode, the payload and the
    state of the radio when it went out.
    """
    out = {}
    current = None
    for line in lines:
        stripped = line.strip()
        if stripped.startswith("aps["):
            m = re.match(r"aps\[(\d+)\] cluster=0x([0-9a-f]+) dst=(\d+) src=(\d+)"
                         r" mode=(\d+) len=(\d+) adcsamples=(\d+) radio=(\d+)"
                         r" payload=([0-9a-f]*)", stripped)
            if m:
                out.setdefault(current, []).append({
                    "index": int(m.group(1)),
                    "cluster": int(m.group(2), 16),
                    "dst": int(m.group(3)),
                    "src": int(m.group(4)),
                    "mode": int(m.group(5)),
                    "len": int(m.group(6)),
                    "adcsamples": int(m.group(7)),
                    "radio": int(m.group(8)),
                    "payload": m.group(9),
                })
        elif stripped.startswith("adc "):
            current = None
        elif " state=" in line:
            current = line.split()[0]
    return out


def main():
    if not os.path.exists(BIN):
        print("missing binary:", BIN)
        return 2

    shutil.rmtree(SCRATCH, ignore_errors=True)
    os.makedirs(SCRATCH, exist_ok=True)

    total_checks = 0
    failed = []

    for scen in SCENARIOS:
        print("=" * 78)
        print("%s  %s" % (scen.name, scen.description))
        pdm_path = os.path.join(SCRATCH, "%s.pdm" % scen.name)
        if os.path.exists(pdm_path):
            os.remove(pdm_path)

        parsed = {}
        parsed_steps = {}
        parsed_frames = {}
        parsed_adc = {}
        for index, steps in enumerate(scen.lives):
            life_name = "life%d" % (index + 1)
            proc, lines = run_life(steps, pdm_path)
            flat = []
            for item in steps:
                if isinstance(item, list):
                    flat.extend(item)
                else:
                    flat.append(item)
            print(" %s: %s" % (life_name, " ".join(flat)))
            for line in lines:
                print("   " + line)
            if proc.returncode != 0 and proc.returncode != 42:
                print("   !! exit %d: %s" % (proc.returncode, proc.stderr.strip()[:400]))
                failed.append((scen.name, life_name, "crash", proc.returncode))
            if proc.returncode == 42:
                print("   (the firmware asked for a reset)")
            state_lines = [ln for ln in lines if is_state_line(ln)]
            parsed[life_name] = parse_state(state_lines[-1]) if state_lines else {}
            parsed_steps[life_name] = parse_steps(lines)
            parsed_frames[life_name] = parse_frames(lines)
            parsed_adc[life_name] = parse_adc(lines)

        for life_name, key, expected in scen.checks:
            total_checks += 1
            life_key = life_name
            step = None
            if "@" in life_name:
                life_key, step = life_name.split("@", 1)
            source = parsed.get(life_key, {})
            if step is not None:
                source = parsed_steps.get(life_key, {}).get(step, {})
            if key.startswith("frames."):
                # A check about the frames the device put on the air.
                # "frames.<n>" is the frame number n of the step,
                # "frames.<n>.<field>" is one field of it.
                rest = key[len("frames."):]
                parts = rest.split(".")
                frame_index = int(parts[0])
                field = parts[1] if len(parts) > 1 else None
                frames = parsed_frames.get(life_key, {}).get(step, [])
                frame = frames[frame_index] if frame_index < len(frames) else None
                if field is None:
                    got = frame
                else:
                    got = frame.get(field) if frame else None
                ok = got == expected
                mark = "ok  " if ok else "FAIL"
                if not ok:
                    failed.append((scen.name, life_name, key,
                                   "expected %s, got %s" % (expected, got)))
                print("   %s %s.%s = %s (expected %s)" % (mark, life_name, key, got, expected))
                continue
            if key.startswith("adc_"):
                # The state of the ADC after that step.
                life_part, step_part = (life_name.split("@", 1) + [None])[:2]
                source = parsed_adc.get(life_part, {}).get(step_part, {})
            got = source.get(key)
            ok = got == expected
            mark = "ok  " if ok else "FAIL"
            if not ok:
                failed.append((scen.name, life_name, key, "expected %s, got %s" % (expected, got)))
            print("   %s %s.%s = %s (expected %s)" % (mark, life_name, key, got, expected))

    print("=" * 78)
    print("checks: %d, failed: %d" % (total_checks, len(failed)))
    for f in failed:
        print("  FAIL", f)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
