#!/usr/bin/env python3
"""Exercise the same ESP-IDF application on two original ESP32 boards."""
import argparse
from contextlib import ExitStack, contextmanager
from pathlib import Path
import re
import secrets
import sys
import time
from serial_test import light_sleep_counts, sleep_timing


class CommandFailure(RuntimeError):
    def __init__(self, name, op, err, reason, joined, left, probes, replies):
        super().__init__(f"{name} {op} failed with {err}, disconnect reason {reason}, "
                         f"joins {joined}, leaves {left}, probes {probes}, ping replies {replies}")
        self.code, self.reason, self.replies = err, reason, replies


class Board:
    def __init__(self, port, name):
        self.port = port
        self.name = name
        self.ready = False
        self.deferred = 0
        self.report_ba = False

    def read_line(self):
        line = self.port.readline()
        mismatch = re.search(rb"Pair policy [0-9]+ channel [0-9]+ secondary [0-9]+ PHY -?[0-9]+ "
                             rb"expected [02] channel [0-9]+", line)
        if mismatch:
            print(mismatch[0].decode(), flush=True)
        if self.report_ba and b"TX Block ACK" in line:
            # Only expose known numeric diagnostics from the serial stream.
            state = re.search(rb"TX Block ACK (?:missing on TID \d+|requested for TID \d+|TID \d+, window \d+)", line)
            if state:
                print(state[0].decode(), flush=True)
        trace = re.search(rb"Pair AP start [0-9]+ changes [0-9]+ before [0-9]+ starts [0-9]+ "
                          rb"moves [0-9,-]+ [0-9,-]+ home [0-9,]+", line)
        if trace:
            raise RuntimeError(f"{self.name} unexpected startup events. {trace[0].decode()}")
        if b"Submitted deferred initial key reply" in line:
            self.deferred += 1
        if any(fault in line for fault in (b"Guru Meditation", b"ESP_ERROR_CHECK failed",
                b"assert failed", b"Rebooting...", b"abort() was called", b"DMA error flags",
                b"watchdog got triggered", b"Brownout", b"CORRUPT HEAP")):
            raise RuntimeError(f"{self.name} reported a firmware fault")
        return line

    def wait(self, timeout=22, stats=None):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            line = self.read_line()
            if b"WIRE " in line:
                return line.partition(b"WIRE ")[2].strip()
            if stats is not None:
                m = re.fullmatch(rb"CedarMAC (buffers|traffic|radio|errors|sleep)((?: [a-z_]+ [0-9]+)+)",
                                 line.strip())
                if m:
                    group = m[1].decode()
                    if group in stats:
                        raise RuntimeError("duplicate statistics group")
                    fields = m[2].decode().split()
                    stats[group] = dict(zip(fields[::2], map(int, fields[1::2])))
        raise RuntimeError(f"{self.name} timed out")

    def require_buffered_delivery(self):
        # The first snapshot can precede the downlink burst. Stay on this
        # association until the next ten-second report if necessary.
        end = time.monotonic() + 12
        while time.monotonic() < end:
            line = self.read_line()
            if b"WIRE " in line:
                raise RuntimeError("unexpected command reply while checking modem sleep")
            if b"PS status" not in line or b"policy max" not in line:
                continue
            m = re.search(rb"cycles (\d+), off (\d+) ms.*buffered (\d+).*longest (\d+) us", line)
            if m and all(int(n) for n in m.groups()):
                # The reference AP has a 100 TU beacon period.
                _, full = sleep_timing(line.decode(errors="replace"), 100 * 1024, "max", 8)
                if full:
                    return tuple(map(int, m.groups()))
        raise RuntimeError("no buffered delivery with an eight-beacon nap on this connection")

    def check_sleep_stats(self, cycles, off_ms, buffered, longest):
        stats = {}
        self.command("T5", stats=stats)
        s = stats.get("sleep", {})
        if (list(stats) != ["sleep"] or s.get("policy") != 2 or s.get("effective") != 2 or
                s.get("locks") != 0 or s.get("naps", 0) < cycles or
                s.get("off_us", 0) < 1000 * off_ms or s.get("buffered", 0) < buffered or
                not longest <= s.get("longest_us", 0) <= s.get("off_us", 0)):
            raise RuntimeError("sleep counters disagree with the current connection")

    def boot(self, *, external=False):
        self.ready = False
        self.port.dtr = False
        self.port.rts = True
        time.sleep(0.14)
        self.port.reset_input_buffer()
        self.port.rts = False
        suffix = b" EXTERNAL HT20 RAM 1" if external else b""
        if self.wait() != b"READY " + self.name.encode() + suffix:
            raise RuntimeError(f"wrong firmware on {self.name}")
        self.ready = True

    def command(self, op, data=b"", stats=None):
        self.port.write(op.encode() + data + b"\n")
        self.port.flush()
        return self.result(op, stats)

    def result(self, op, stats=None):
        line = self.wait(stats=stats)
        result = re.fullmatch(rb"RESULT (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)", line)
        if not result:
            raise RuntimeError(f"invalid {self.name} reply for {op}")
        err, reason, joined, left, probes, replies = map(int, result.groups())
        if err:
            raise CommandFailure(self.name, op, err, reason, joined, left, probes, replies)
        return joined, left, probes, replies

    def measure(self, op, field):
        self.port.write(op + b"\n")
        self.port.flush()
        result = re.fullmatch(field + rb" (-?\d+)", self.wait())
        if not result:
            raise RuntimeError(f"invalid {self.name} measurement for {op!r}")
        return int(result[1])

    def retry_trial(self, limit, scenario):
        op = f"RT{limit}"
        self.port.write(op.encode() + b"\n")
        self.port.flush()
        # Count new authentication exchanges, not individual retransmissions.
        marker = (rb"wifi:state: init -> auth " if self.name == "idf" else
                  rb"cedarmac: Authentication attempt 1\b")
        attempts = 0
        end = time.monotonic() + 70
        while time.monotonic() < end:
            line = self.read_line()
            if re.search(marker, line):
                attempts += 1
            if b"WIRE " not in line:
                continue
            report = re.fullmatch(rb"RETRY (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)",
                                  line.partition(b"WIRE ")[2].strip())
            if not report:
                raise RuntimeError(f"{self.name} missing retry report for {op}")
            self.result(op)
            scan, count, reason, joins, leases, ms = map(int, report.groups())
            details = (f"{self.name} fast scan {scenario}, retries {count}, attempts {attempts}, "
                       f"reason {reason}, associations {joins}, leases {leases}, {ms} ms")
            if scenario == "success":
                valid = (attempts, reason, joins, leases) == (1, 0, 1, 1)
            elif scenario == "missing":
                valid = (attempts, reason, joins, leases) == (0, 201, 0, 0)
            else:
                valid = attempts == limit + 1 and reason not in (0, 201) and not joins and not leases
            if scan != 0 or count != limit or not valid:
                raise RuntimeError(f"Unexpected {details}, requested fast scan with {limit} retries")
            return details
        raise RuntimeError(f"{self.name} timed out waiting for {op}")

    def vendor_report(self, expected):
        self.port.write(b"W\n")
        self.port.flush()
        result = re.fullmatch(rb"VENDOR (\d+)", self.wait())
        if not result:
            raise RuntimeError(f"invalid {self.name} vendor element report")
        seen = int(result[1])
        if seen != expected:
            raise RuntimeError(f"{self.name} saw vendor slots {seen:#05x}, expected {expected:#05x}")

    def rate_report(self, sender, ap, disabled):
        self.port.write(b"I\n")
        self.port.flush()
        result = re.fullmatch(rb"RATES (\d+) (\d+) (\d+) (\d+) (\d+)", self.wait())
        if not result:
            raise RuntimeError(f"invalid {self.name} rate report")
        # Each bit identifies a tagged frame type. The IDF AP already
        # uses 6 Mbps for the association response at its default setting.
        types = 0x15 if ap else 0x0a
        ofdm = types if disabled else 0x10 if ap and sender == "idf" else 0
        expected = (types, types, types ^ ofdm, ofdm, 0)
        seen = tuple(map(int, result.groups()))
        if seen != expected:
            raise RuntimeError(f"{self.name} saw rate masks {seen} from {sender}, expected {expected}")

    def diagnostics(self, role=None):
        self.command("Z")
        names = ["buffers", "traffic", "radio", "errors", "sleep"]
        groups = [[], *([name] for name in names), names, []]
        for index, expected in enumerate(groups):
            stats = {}
            self.command(f"T{index}", stats=stats)
            if self.name != "cedar":
                continue
            if list(stats) != expected:
                raise RuntimeError(f"unexpected statistics groups for mask test {index}")
            if index != 6:
                continue
            running = role is not None
            if (stats["buffers"].get("rx_pool") != (10 if running else 0) or
                    stats["radio"].get("channel") != (6 if running else 0)):
                raise RuntimeError("statistics contain stale radio state")
            traffic = stats["traffic"]
            if running:
                fields = ("sta_tx", "sta_rx") if role == "station" else ("ap_tx_done", "ap_rx", "beacons")
                if not all(traffic.get(key, 0) for key in fields):
                    raise RuntimeError(f"missing {role} traffic counters")
            elif any(traffic.values()):
                raise RuntimeError("statistics retained traffic after shutdown")


def profiles():
    # Separate, throwaway passwords and names, never printed or saved.
    return secrets.token_hex(28).encode()


def single(ap, station, hidden=False, strongest=False):
    auth = profiles()
    ap.command("H" if hidden else "A", auth)
    station.command("O" if strongest else "S", auth)
    station.command("F")
    for attempt in range(2):
        station.command("C")
        joined, left, probes, _ = ap.command("L")
        if joined != attempt + 1 or left != attempt:
            raise RuntimeError(f"{ap.name} did not report the expected client events")
        if ap.name == "cedar" and not probes:
            raise RuntimeError("missing probe request event")
        station.command("U")
        station.command("M")
        time.sleep(2)
        ap.command("P")
        if station.name == "cedar":
            station.check_sleep_stats(*station.require_buffered_delivery())
        station.command("D")
        ap.command("E")
        print(f"PASS  {station.name} station, {ap.name} {'hidden ' if hidden else ''}AP, "
              f"{'RSSI selection, ' if strongest else ''}"
              f"{'reconnect' if attempt else 'first join'}, DHCP, client AID and ping", flush=True)
    station.command("Q")
    ap.command("Q")


def ap_start_events(board):
    auth = profiles()
    board.command("S", auth)
    board.command("Q")
    board.command("20A", auth)
    print(f"PASS  {board.name} 20 MHz AP start and restart, channel events and final width", flush=True)


def live_roles(cedar, reference):
    auth = profiles()
    # Configure both profiles before the live station start.
    cedar.command("A", auth)
    cedar.command("Q")
    cedar.command("S", auth)
    cedar.command("RB")
    reference.command("S", auth)
    reference.command("C")
    cedar.command("L")
    reference.command("U")
    first = reference.measure(b"TI", b"HOST")
    reference.result("TI")
    for op in ("RA", "RX", "RB", "RA"):
        joined, left, _, _ = cedar.command(op)
        current = reference.measure(b"TI", b"HOST")
        reference.result("TI")
        if (joined, left, current) != (1, 0, first):
            raise RuntimeError("A retained AP lost its client or lease during mode change")
        reference.command("U")
        cedar.command("P")
    reference.command("D")
    cedar.command("E")
    reference.command("Q")
    cedar.command("RS")
    # Reuse the station port on the same start after removing the AP.
    reference.command("A", auth)
    cedar.command("C")
    reference.command("L")
    cedar.command("U")
    cedar.command("D")
    reference.command("E")
    cedar.command("Q")
    reference.command("Q")
    print("PASS  Live mode events, AP client retained, busy removal refused, STA reuse, DHCP and pings",
          flush=True)


def fast_retries(ap, station):
    for scenario, limit in (("success", 2), ("missing", 2), ("failure", 0), ("failure", 1), ("failure", 2)):
        ap.boot()
        station.boot()
        profile = profiles()
        if scenario != "missing":
            ap.command("A", profile)
        if scenario == "failure":
            # Keep the throwaway SSID and use a single different test
            # passphrase throughout this connection, just as in the emulator.
            profile = profile[:8] + profiles()[8:]
        station.command("S", profile)
        details = station.retry_trial(limit, scenario)
        if scenario == "success":
            if ap.command("L")[:2] != (1, 0):
                raise RuntimeError(f"{ap.name} did not report exactly one client")
            station.command("U")
            ap.command("P")
        station.command("Q")
        if scenario != "missing":
            ap.command("Q")
        print(f"PASS  {details}", flush=True)


def security_selection(ap, station, interface):
    from wifi_lab import wireless_ap

    gaps = []
    for linux_sae in (False, True):
        auth = profiles()
        ap.command("A" if linux_sae else "2", auth)
        station.command("X", auth)
        station.command("s")
        with wireless_ap(interface, b"link-5-" + auth[:8], auth[32:], sae=linux_sae):
            time.sleep(0.5)  # Let the temporary AP start beaconing before the first dwell.
            for attempt in range(2):
                station.command("SR" if linux_sae else "C")
                gap = station.measure(b"SX", b"DIFFERENCE")
                station.result("SX")
                gaps.append(gap)
                if not linux_sae:
                    ap.command("L")
                    station.command("U")
                station.command("D")
                if not linux_sae:
                    ap.command("E")
                print(f"PASS  Join {attempt + 1}, both candidates, WPA3 selected, two retries configured, "
                      f"WPA2 minus WPA3 signal {gap:+d} dB, "
                      f"{'Linux AP without IP' if linux_sae else 'ESP32 AP, DHCP and five pings'}", flush=True)
        station.command("Q")
        ap.command("Q")
    if max(gaps) <= 0:
        raise RuntimeError("Need a louder WPA2 AP to distinguish security ranking from RSSI")


def scan_join(ap, station, direct=False):
    auth = profiles()
    ap.command("H", auth)
    station.command("S", auth)
    if direct:
        station.command("CC")
    else:
        station.command("FM")
        station.command("C")
    ap.command("L")
    station.command("U")
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")
    check = "direct join with no additional scan" if direct else "last in a four-name scan"
    print(f"PASS  Hidden AP {check}, WPA2, DHCP and ping", flush=True)


def sleep_snapshot(board, step):
    end = time.monotonic() + 20
    counts = None
    while time.monotonic() < end:
        line = board.read_line()
        sample = light_sleep_counts(line.decode(errors="replace"))
        if sample:
            counts = sample
        heap = re.fullmatch(rb"PAIR HEAP (\d+) (\d+)", line.strip())
        if heap:
            print(f"{board.name} internal heap free {int(heap[1])} bytes, "
                  f"largest block {int(heap[2])} bytes", flush=True)
        if b"WIRE " in line:
            marker = line.partition(b"WIRE ")[2].strip()
            result = re.match(rb"RESULT (\d+) ", marker)
            if result:
                raise RuntimeError(f"{board.name} sleep test stopped before snapshot {step}, "
                                   f"result {int(result[1])}, check station profiling settings")
            if marker != f"SLEEP {step}".encode():
                raise RuntimeError(f"{board.name} missing light sleep marker {step}")
            if counts is None:
                raise RuntimeError(f"{board.name} missing CPU counters at light sleep snapshot {step}")
            return counts
    raise RuntimeError(f"{board.name} timed out waiting for light sleep snapshot {step}")


def check_sleep_steps(samples, blocked):
    if len(samples) != 7:
        raise RuntimeError("incomplete CPU sleep profile")
    if any(b < a for prev, cur in zip(samples, samples[1:]) for a, b in zip(prev, cur)):
        raise RuntimeError("power manager counters reset during test")
    delta = [b[0] - a[0] for a, b in zip(samples, samples[1:])]
    continuous, forced, idle, _, downlink, restored = delta
    if continuous or forced or restored:
        raise RuntimeError("CPU slept during continuous reception or a force-wake lock")
    if blocked and any(delta):
        raise RuntimeError("CPU slept while the application held a no-light-sleep lock")
    if not blocked and (not idle or not downlink):
        raise RuntimeError("successful CPU sleep required both before and during downlink")
    return delta, samples[-1][1] - samples[0][1]


def light_sleep(ap, station):
    auth = profiles()
    ap.command("A", auth)
    station.command("8" if station.name == ap.name else "S", auth)
    station.command("s")
    station.command("C")
    ap.command("L")
    naps = buffered = 0
    for mode, label in enumerate(("minimum with application lock", "minimum", "maximum")):
        op = f"L{mode}"
        station.port.write(op.encode() + b"\n")
        station.port.flush()
        samples = [sleep_snapshot(station, step) for step in range(5)]
        time.sleep(1.2)
        ap.command("P")
        samples += [sleep_snapshot(station, step) for step in (5, 6)]
        station.result(op)
        delta, rejected = check_sleep_steps(samples, blocked=mode == 0)
        print(f"{station.name} {label} light sleep entries per step {delta}, rejected {rejected}", flush=True)
        if station.name == "cedar":
            stats = {}
            station.command("T5", stats=stats)
            s = stats.get("sleep", {})
            if s.get("effective") != 0 or s.get("locks") != 0:
                raise RuntimeError("failed to resume continuous reception")
            print(f"CedarMAC naps {s['naps']}, buffered {s['buffered']}, missed {s['missed']}, "
                  f"longest PHY nap {s['longest_us']} us", flush=True)
            if s["naps"] <= naps or s["buffered"] <= buffered:
                raise RuntimeError("no fresh modem naps or buffered traffic on this policy")
            naps, buffered = s["naps"], s["buffered"]
        print(f"PASS  {station.name} {label}, sleep policy, wake lock, local and AP pings, "
              "same association and DHCP lease", flush=True)
    station.command("D")
    joined, left, _, _ = ap.command("E")
    if (joined, left) != (1, 1):
        raise RuntimeError("expected one association over both sleep policies")
    station.command("Q")
    ap.command("Q")


def disconnect_after_sleep(ap, station):
    auth = profiles()
    ap.command("A", auth)
    station.command("S", auth)
    station.command("s")  # 260 ms discovery dwell on each join
    # Wake at different points in the eight-beacon listen interval.
    for index, delay in enumerate((1.25, 1.5, 1.75, 2.0) * 3, 1):
        station.command("C")
        joined, left, _, _ = ap.command("L")
        if (joined, left) != (index, index - 1):
            raise RuntimeError("unexpected AP join or leave count")
        station.command("M")
        time.sleep(delay)
        # Initial DHCP traffic and PM retries can delay the first nap.
        deadline = time.monotonic() + 5
        while True:
            stats = {}
            station.command("T5", stats=stats)
            sleep = stats.get("sleep", {})
            if sleep.get("effective") == 2 and sleep.get("naps") and sleep.get("off_us"):
                break
            if time.monotonic() >= deadline:
                raise RuntimeError("station did not enter maximum modem sleep before disconnect")
            time.sleep(0.4)
        station.command("D")
        joined, left, _, _ = ap.command("E")
        if (joined, left) != (index, index):
            raise RuntimeError("AP retained the departing station")
        print(f"PASS  Station disconnect after maximum modem sleep {index}/12", flush=True)
    station.command("Q")
    ap.command("Q")


def country(ap, station, code):
    auth = profiles()
    ap.command("c" + code)
    ap.command("A", auth)
    ap.command("g" + code)
    station.command("c01")
    station.command("S", auth)
    station.command("p" + code)
    station.command("g01")
    station.command("C")
    station.command("g" + code)
    station.command("U")
    station.command("D")
    station.command("g01")
    station.command("Q")
    ap.command("Q")
    ap.command("c01")
    print(f"PASS  {station.name} station, {ap.name} AP, Country IE, 802.11d join, DHCP, ping and reset",
          flush=True)


def window_cpu(station):
    station.port.write(b"N4\n")
    counts = sleep_snapshot(station, 7)
    station.result("N4")
    return counts[0]


def window_timing(name, policy, width, line):
    report = re.fullmatch(rb"WINDOWS ((?:\d+ ){5}\d+)", line)
    if not report:
        error = re.match(rb"RESULT (\d+)", line)
        status = int(error[1]) if error else "unknown"
        raise RuntimeError(f"{name} window trial {policy} failed with status {status}")
    slowest, *gaps = map(int, report[1].split())
    expected = policy * 102400  # AP uses 100 TU beacons.
    if name == "idf" and policy == 2:
        # The reference with an eight-beacon listen interval also uses
        # its local 200 ms timer and can realign to a later beacon.
        regular = sum(195000 <= gap <= 210000 for gap in gaps)
        cadence = regular >= 4 and all(190000 <= gap <= 307200 for gap in gaps)
    else:
        cadence = all(abs(gap - expected) <= 9000 for gap in gaps)
    if not cadence or not 0 < slowest < width * 1000:
        raise RuntimeError(f"window timing mismatch, gaps {gaps} us, slowest echo {slowest} us")
    print(f"PASS  {name} six ESP-NOW echoes, gaps {gaps} us, "
          f"slowest echo {slowest} us in {width} ms window", flush=True)


def wake_windows(ap, station, light=False):
    auth = profiles()
    ap.command("A", auth)
    station.command("S", auth)
    station.command("C")
    ap.command("L")
    ap.command("N0")
    station.command("N0")
    for policy, width in ((1, 20), (2, 60)):
        if station.name == "cedar":
            before = {}
            station.command("T5", stats=before)
        if light:
            previous_cpu = window_cpu(station)
        op = f"N{policy}"
        station.port.write(op.encode() + b"\n")
        window_timing(station.name, policy, width, station.wait())
        station.result(op)
        if light:
            delta = window_cpu(station) - previous_cpu
            if delta <= 0:
                raise RuntimeError("no automatic light sleep between ESP-NOW events")
            print(f"PASS  {delta} successful CPU sleeps during the trial", flush=True)
        if station.name == "cedar":
            stats = {}
            station.command("T5", stats=stats)
            s = stats["sleep"]
            naps = s["naps"] - before["sleep"]["naps"]
            off = s["off_us"] - before["sleep"]["off_us"]
            if s["effective"] != policy or naps <= 0 or off <= 0 or s["locks"]:
                raise RuntimeError("no modem sleep between ESP-NOW events")
            print(f"PASS  {naps} new PHY naps, {off} us off", flush=True)
        ap.command("P")
        station.command("U")
        print(f"PASS  {station.name} ten ping replies with window {width} ms on one lease", flush=True)
    station.command("N3")
    ap.command("N3")
    station.command("D")
    joined, left, _, _ = ap.command("E")
    if joined != 1 or left != 1:
        raise RuntimeError("ESP-NOW windows interrupted the association")
    station.command("Q")
    ap.command("Q")


def offchannel(ap, station, repeat=False):
    auth = profiles()
    ap.command("A", auth)
    station.command("S", auth)
    station.command("C")
    ap.command("L")
    station.command("U")
    station.command("w")  # returns while the station is away from its AP
    ap.command("P")
    station.command("y")
    station.command("M")
    # Exercise different points in the eight-beacon sleep cycle.
    delays = (1.5, 0.23, 0.8, 1.1) * 4 if repeat else (1.5,)
    for pause in delays:
        time.sleep(pause)
        station.command("e")
    station.command("x")  # ESP-NOW temporary channel on the same association
    station.command("U")
    station.command("D")
    joined, left, _, _ = ap.command("E")
    if joined != 1 or left != 1:
        raise RuntimeError("the visit interrupted the association")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  {station.name} connected Wi-Fi and ESP-NOW ROC, downlink, sleep/cancel x{len(delays)}, "
          "same association and DHCP lease", flush=True)


def transmit_power(ap, station):
    auth = profiles()
    ap.command("A", auth)
    station.command("S", auth)
    station.command("C")
    power = []
    signal = []
    for op, limit in ((b"n", 80), (b"m", 44), (b"l", 8), (b"n", 80)):
        power.append(ap.measure(op, b"POWER"))
        if power[-1] > limit:
            raise RuntimeError("PHY readback exceeds requested maximum")
        time.sleep(0.25)
        signal.append(station.measure(b"q", b"SIGNAL"))
        station.command("U")
    print(f"{ap.name} AP, quarter-dBm readbacks {power}, mean beacon RSSI in dBm {signal}", flush=True)
    if not (power[0] > power[1] > power[2] and power[0] == power[3]):
        raise RuntimeError("inconsistent PHY readback across power levels")
    if min(signal[0], signal[3]) - signal[2] < 3:
        raise RuntimeError("inconclusive RSSI change, check separation and interference")
    station.command("D")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  {ap.name} AP power limits, peer RSSI, restoration and pings at all levels", flush=True)


def mbo(ap, station):
    auth = profiles()
    ap.command("G", auth)
    ap.command("TM0")
    station.command("e", auth)
    station.command("TM1")
    station.command("C")
    ap.command("L")
    ap.command("TM1")
    station.command("U")
    for op in ("TM2", "TM3"):
        station.command(op)
        ap.command(op)
    station.command("U")
    ap.command("P")
    station.command("D")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  {station.name} MBO admission, preferences at join, protected updates, clearing and pings", flush=True)


def measurements(ap, station):
    auth = profiles()
    ap.command("G", auth)
    station.command("8" if station.name == ap.name else "K", auth)
    station.command("C")
    ap.command("L")
    station.command("M0")
    station.command("U")
    # Read the association cache before the passive request starts a new survey.
    last = 0
    for command in ("TKL", "TKT", "TKP"):
        ap.port.write(command.encode() + b"\n")
        ap.port.flush()
        line = ap.wait()
        match = re.fullmatch(rb"RM (\d+) (\d+) (\d+) (\d+) (-?\d+) (-?\d+) (\d+) (\d+)", line)
        if not match:
            raise RuntimeError(f"{ap.name} {command} failed before reporting a measurement")
        kind, status, token, rcpi, power, margin, channel, duration = map(int, match.groups())
        detail = (f"TX {power} dBm, margin {margin} dB" if command == "TKL" else
                  f"channel {channel}, duration {duration} TU")
        print(f"{command} status {status}, RCPI {rcpi}, {detail}", flush=True)
        ap.result(command)
        if kind != {"TKL": 1, "TKT": 2, "TKP": 3}[command] or not token or token == last:
            raise RuntimeError("unexpected 802.11k measurement type or dialog token")
        last = token
    station.command("U")
    ap.command("P")
    station.command("D")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  {station.name} PMF link, passive and table measurements with bidirectional pings", flush=True)


def reports(ap, station):
    auth = profiles()
    ap.command("0", auth)
    ap.command("k")
    station.command("8" if ap.name == station.name else "K", auth)
    station.command("C")
    ap.command("L")
    station.command("k")
    print(f"PASS  {station.name} received two 802.11k reports, distinct tokens, matching BSSID, channel and preference",
          flush=True)
    ap.command("z")
    station.command("z")
    station.command("U")
    ap.command("P")
    print("PASS  Empty timeout event after AP reporting stopped, ten WPA2 pings", flush=True)
    station.command("D")
    station.command("Q")
    ap.command("Q")


def transitions(ap, station):
    auth = profiles()
    ap.command("0", auth)
    ap.command("k")
    ap.command("b")
    station.command("8" if ap.name == station.name else "K", auth)
    station.command("C")
    ap.command("L")
    station.command("v")
    ap.command("r")
    print(f"PASS  {station.name} sent 802.11v query with RSSI reason and one candidate, "
          "declined missing target", flush=True)
    station.command("M")
    time.sleep(2)
    ap.command("a")
    if station.name == "cedar":
        station.check_sleep_stats(*station.require_buffered_delivery())
        print("PASS  Buffered 802.11v request and eight-beacon modem sleep", flush=True)
    station.command("U")
    joined, left, _, _ = ap.command("P")
    if (joined, left) != (1, 0):
        raise RuntimeError("transition changed the association")
    print("PASS  Unsolicited transition request declined, original association and ten pings",
          flush=True)
    station.command("D")
    station.command("Q")
    ap.command("Q")


def reference_ft(ap, station, stress=False):
    auth = profiles()
    ap.command("f", auth)
    station.command("i", auth)
    count = 25 if stress else 3
    for attempt in range(count):
        changed = attempt > 0 and attempt % 2 == 0
        if changed:
            ap.command("4")
            time.sleep(0.15)
        station.command("C")
        joined, left, _, _ = ap.command("L")
        if (joined, left) != (attempt + 1, attempt):
            raise RuntimeError("unexpected FT client event counts")
        ap.command("h" if attempt else "u")
        # Mix rapid departures with longer visits spanning the group
        # rekey timer. Check both directions and both types of reconnect.
        traffic = not stress or attempt in (1, 8, 15, 24)
        if traffic:
            station.command("U")
            ap.command("P")
        station.command("D")
        ap.command("E")
        stage = "new BSSID" if changed else "same AP" if attempt else "initial join"
        print(f"PASS  ESP-IDF station, FT-PSK {attempt + 1}/{count} {stage}, DHCP"
              f"{' and ten pings' if traffic else ''}", flush=True)
    station.command("Q")
    ap.command("Q")


def roam(ap, station, cross_channel, ft=False, busy=False, moves=1, sae=False):
    auth = profiles()
    ap.command("F" if sae else "f" if ft else "0", auth)
    if moves > 1 and not sae:
        # Start with a local address so alternating twice returns to
        # exactly the first BSSID, including its local bit.
        ap.command("4")
    assisted = ft and cross_channel
    if assisted:
        ap.command("k")
        ap.command("b")
    station.command("V" if sae else "t" if ft else "8", auth)
    before = station.deferred
    station.command("C")
    if busy and station.deferred - before < 2:
        raise RuntimeError("initial join did not defer both key replies, check the busy-slot build")
    ap.command("L")
    for board in (ap, station):
        board.command("u" if ft else "o")
    if assisted:
        station.command("M")
        time.sleep(2)
        station.command("k")
        station.command("v")
        ap.command("r")
        print("PASS  FT station received neighbor reports and declined the absent target in maximum modem sleep",
              flush=True)
    station.command("U")
    station.command("2")
    station.command("U")
    print("PASS  Off-channel search returned to the same AP, lease and working connection", flush=True)
    channel = 6
    for _ in range(moves):
        before = station.deferred
        station.command("+")
        start = time.monotonic()
        station.command("7" if cross_channel else "3")
        if cross_channel:
            channel = 11 if channel == 6 else 6
        finish_move(ap, station, start, cross_channel, ft, channel, sae)
        if busy:
            if station.deferred - before < 2:
                raise RuntimeError("reassociation did not defer both key replies")
            print("PASS  Delayed both WPA2 key replies on the initial join and reassociation", flush=True)
    end_roam(ap, station)
    if moves > 1:
        print(f"PASS  {moves} moves with one DHCP lease and a fresh roaming event each time", flush=True)


def assisted_transition(ap, station, query):
    # Only the AP needs the separate test image with a staged BSSID.
    auth = profiles()
    ap.command("j", auth)
    ap.command("k")
    ap.command("b")
    station.command("t", auth)
    station.command("C")
    ap.command("L")
    for board in (station, ap):
        board.command("u")
    station.command("j")  # Remember the expected BSSID and original lease.
    station.command("k")
    station.command("U")
    ap.command("d")  # Begin advertising the next BSSID on this channel.
    station.command("+")
    start = time.monotonic()
    if query:
        station.command("v")
    ap.command("r" if query else "a")
    print(f"PASS  802.11k reports and 802.11v acceptance of the advertised target "
          f"({'station query' if query else 'unsolicited request'})", flush=True)
    finish_move(ap, station, start, False, True, 6)
    end_roam(ap, station)


def finish_move(ap, station, start, cross_channel, ft, channel, sae=False):
    ap.command("9" if cross_channel else "4")
    station.command("5")
    elapsed = time.monotonic() - start
    for board in (ap, station):
        board.command("h" if ft else "o")
    ap.command("P")
    station.port.write(b"-\n")
    result = re.fullmatch(rb"GAP (\d+) (\d+) (\d+)", station.wait())
    if not result:
        raise RuntimeError("missing replies on one side of the roam")
    gap, received, sent = map(int, result.groups())
    if not 0 < gap < 6_000_000 or not 4 <= received <= sent == 40:
        raise RuntimeError("invalid roaming probe counters")
    print(f"PASS  {received}/{sent} probes at 50 ms intervals, "
          f"{gap / 1000:.1f} ms between replies across the move", flush=True)
    station.command("U")
    print(f"PASS  Changed BSSID on channel {channel}, "
          f"{'FT-SAE handoff' if sae else 'FT-PSK handoff' if ft else 'WPA2'}, one lease and ten pings "
          f"({elapsed:.3f} s including serial commands and AP restart)", flush=True)


def end_roam(ap, station):
    station.command("D")
    station.command("Q")
    ap.command("Q")


def channel_switch(ap, station):
    auth = profiles()
    ap.command("A", auth)
    station.command("8" if ap.name == station.name else "S", auth)
    station.command("C")
    ap.command("L")
    station.command("U")
    for target in ("1", "6"):
        ap.command(target)
        station.command(target)
        station.command("U")
        joined, left, _, _ = ap.command("P")
        if (joined, left) != (1, 0):
            raise RuntimeError("channel switch broke the association")
        print(f"PASS  {station.name} followed AP to channel {target}, same AID, "
              "one channel event and ten pings", flush=True)
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")


def ibss(first, second):
    for creator, listener in ((first, second), (second, first)):
        name = secrets.token_hex(8).encode()
        listener.command("I-", name)
        creator.command("I+", name)
        # The creator surveys for 1.1 s. Give both static interfaces
        # several beacon intervals to come up before the first ARP.
        time.sleep(1.7)
        for board in (creator, listener):
            board.command("IP")
        creator.command("Q")
        listener.command("I0")
        listener.command("Q")
        print("PASS  IBSS beacons and ACKs on both boards, ten pings and peer expiry", flush=True)


def key_split(cedar, reference):
    for reservation in (6, 10, 9):
        both = reservation < 10
        auth = profiles()
        cedar.command(f"K{reservation:X}")
        cedar.command("B" if both else "S", auth)
        reference.command("B" if both else "A", auth)
        links = [(cedar, reference)]
        if both:
            links.append((reference, cedar))
        for station, ap in links:
            station.command("C")
            ap.command("L")
        keys = secrets.token_hex(32).encode()
        reference.command("NA", keys)
        cedar.command("NS", keys)
        cedar.command("NE")
        for station, ap in links:
            station.command("U")
            ap.command("P")
            cedar.command("NE")
        for board in (cedar, reference):
            board.command("N3")
        for station, ap in links:
            station.command("D")
            ap.command("E")
        for board in (cedar, reference):
            board.command("Q")
        print(f"PASS  ESP-NOW encrypted echo in slot {reservation}, "
              f"{len(links)} protected Wi-Fi links, bidirectional pings", flush=True)


def combined(cedar, reference):
    auth = profiles()
    cedar.command("B", auth)
    reference.command("B", auth)
    for station, ap in ((cedar, reference), (reference, cedar)):
        station.command("C")
        ap.command("L")
    for board in (cedar, reference):
        board.command("U")
        board.command("P")
    cedar.command("D")
    reference.command("E")
    reference.command("U")
    cedar.command("C")
    reference.command("L")
    cedar.command("U")
    reference.command("U")
    cedar.command("K")
    reference.command("X")
    cedar.command("E")
    cedar.command("D")
    reference.command("E")
    reference.command("Q")
    cedar.command("Q")
    print("PASS  Both APSTA links, bidirectional ping and one station reconnect while its AP stays up",
          flush=True)


def vendor(ap, station):
    auth = profiles()
    ap.command("A", auth)
    station.command("S", auth)
    for op, slots in (("V", 0x3ff), ("J", 0x155)):
        ap.command(op)
        station.command(op)
        if op == "J":
            # Let any beacon already queued with slot 1 leave the radio.
            time.sleep(0.3)
            ap.command("R")
            station.command("R")
        station.command("F")
        station.command("C")
        ap.command("L")
        station.command("U")
        # Two bits per frame type, in the order of wifi_vendor_ie_type_t.
        ap.vendor_report(0x0cc & slots)       # Probe and association requests.
        station.vendor_report(0x333 & slots)  # Beacon, probe and association responses.
        station.command("D")
        ap.command("E")
    for board in (ap, station):
        board.command("Y")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  {ap.name} AP and {station.name} station, ten vendor slots, removal and WPA2 reconnect",
          flush=True)


def ofdm(ap, station):
    # Change one setting at a time, ending with both defaults restored.
    for ap_off, sta_off in ((True, False), (True, True), (False, True), (False, False)):
        auth = profiles()
        ap.command("G1" if ap_off else "G0")
        station.command("G1" if sta_off else "G0")
        ap.command("A", auth)
        station.command("S", auth)
        for board in (ap, station):
            board.command("V")
            board.command("N")
        station.command("F")
        station.command("C")
        ap.command("L")
        station.command("U")
        ap.command("P")
        ap.rate_report(station.name, False, sta_off)
        station.rate_report(ap.name, True, ap_off)
        station.command("D")
        ap.command("E")
        for board in (station, ap):
            board.command("J")
            board.command("Y")
            board.command("Q")
        print(f"PASS  {ap.name} AP 11b {'off' if ap_off else 'on'}, "
              f"{station.name} station 11b {'off' if sta_off else 'on'}, "
              "tagged management rates, WPA2 and 10 pings",
              flush=True)


def protected_link(ap, station, ap_mode="G", sta_mode="g", name="WPA2 with required PMF"):
    auth = profiles()
    ap.command(ap_mode, auth)
    station.command(sta_mode, auth)
    for attempt in (1, 2):
        station.command("C")
        ap.command("L")
        station.command("U")
        ap.command("P")
        if attempt == 1:
            station.command("D")
        else:
            ap.command("K")
            station.command("X")
        joined, left, _, _ = ap.command("E")
        if joined != attempt or left != attempt:
            raise RuntimeError("unexpected protected association count")
        print(f"PASS  {ap.name} AP and {station.name} station, {name}, DHCP and ten pings, "
              f"{'station' if attempt == 1 else 'AP'} departure", flush=True)
    station.command("Q")
    ap.command("Q")


def sae_cache(ap, station):
    auth = profiles()
    ap.command("2", auth)
    station.command("6", auth)
    for path, description in (("SAE", "fresh exchange"), ("PMKSA", "cached session"),
                              ("RENEW", "new SAE after AP reset")):
        if path == "RENEW":
            ap.boot()
            ap.command("2", auth)
        station.command("C")
        station.command(path)
        ap.command("L")
        station.command("U")
        ap.command("P")
        station.command("D")
        ap.command("E")
        print(f"PASS  WPA3 {description}, DHCP, ten pings and departure", flush=True)
    station.command("Q")
    ap.command("Q")


def sae_restarts(ap, station):
    # Exercise a new H2E mapping on each run, including mixed APs.
    for i in range(20):
        auth = profiles()
        ap.command("3" if i % 2 else "2", auth)
        station.command("7" if i % 2 else "6", auth)
        station.command("C")
        ap.command("L")
        if i % 5 == 0:
            station.command("U")
            ap.command("P")
        station.command("D")
        joins, leaves, _, _ = ap.command("E")
        if (joins, leaves) != (1, 1):
            raise RuntimeError("unexpected SAE client count")
        station.command("Q")
        ap.command("Q")
        print(f"PASS  WPA3 H2E {station.name} station, fresh network {i + 1}/20, DHCP and departure",
              flush=True)


def carrier_sense(ap, station):
    auth = profiles()
    ap.command("A", auth)
    station.command("S", auth)
    station.command("C")
    ap.command("L")
    station.command("CS1")
    station.command("U")
    station.command("CS0")
    station.command("U")
    station.command("D")
    joined, left, _, _ = ap.command("E")
    if joined != 1 or left != 1:
        raise RuntimeError("carrier sense interrupted the association")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  {station.name} dynamic carrier sense, PHY update and reset, ten pings on one lease",
          flush=True)


def link_quality(cedar, reference):
    for ap, station in ((cedar, reference), (reference, cedar)):
        auth = profiles()
        ap.command("A", auth)
        station.command("S", auth)
        for _ in range(2):
            station.command("C")
            ap.command("L")
            station.command("U")
            ap.command("P")
            cedar.command("TQ")
            station.command("D")
            ap.command("E")
            cedar.command("Tq")
        station.command("Q")
        ap.command("Q")
        print(f"PASS  {ap.name} AP and {station.name} station, link rates, noise and reconnect", flush=True)


def peer_stats(ap, station):
    def snapshot():
        ap.port.write(b"TA\n")
        line = ap.wait()
        if not re.fullmatch(rb"PEER(?: \d+){7}", line):
            raise RuntimeError("Missing SoftAP peer statistics")
        ap.result("TA")
        return tuple(map(int, line.split()[1:]))

    auth = profiles()
    ap.command("A", auth)
    station.command("S", auth)
    last = None
    for _ in range(2):
        station.command("C")
        ap.command("L")
        before = snapshot()
        if any(before[2:6]) or (last and (last[0] != before[0] or last[1] == before[1])):
            raise RuntimeError("Expected a fresh association and sleep counters on the same AID")
        station.command("M")
        time.sleep(0.45)
        ap.command("P")
        last = snapshot()
        buffered, tim, polls, releases, acked = (a - b for a, b in zip(last[2:], before[2:]))
        # A station may wake with PM=0 instead of retrieving each packet by PS-Poll.
        if (before[:2] != last[:2] or min(buffered, tim) < 1 or
                not 0 <= releases <= polls or acked < 5):
            raise RuntimeError(f"Unexpected delivery counts {buffered}, {tim}, {polls}, {releases}, {acked}")
        station.command("M0")
        station.command("D")
        ap.command("E")
        ap.command("Ta")
        print(f"PASS  SoftAP buffered {buffered}, TIM {tim}, polls {polls}, "
              f"releases {releases}, ACKs {acked}, snapshot removed at disconnect", flush=True)
    station.command("Q")
    ap.command("Q")


def member_snapshot(ap):
    ap.port.write(b"TM\n")
    line = ap.wait()
    if not re.fullmatch(rb"MEMBERS(?: \d+){8}", line):
        raise RuntimeError("Missing live SoftAP member counters")
    joined, left, _, _ = ap.result("TM")
    names = ("clients", "association", "generation", "asleep", "buffered", "tim", "acked", "drops")
    values = dict(zip(names, map(int, line.split()[1:])))
    if values["clients"] != joined - left:
        raise RuntimeError("SoftAP member count disagrees with association events")
    return values


def group_delivery(ap, station):
    station.port.write(b"TG\n")
    time.sleep(0.25)
    ap.command("TG")
    n = re.fullmatch(rb"GROUP (\d+)", station.wait())
    if not n:
        raise RuntimeError("Missing broadcast count")
    station.result("TG")
    return int(n[1])


def timer_reconnect(ap, station):
    """Same timer, station board and AP for CedarMAC and the stock driver."""
    auth = profiles()
    ap.command("A", auth)
    station.command("p", auth)

    def join(label, channel, hint):
        station.port.write(f"SJ{channel}\n".encode())
        result = station.wait()
        row = re.fullmatch(rb"JOIN (\d+) (\d+) (\d+) (\d+) (\d+)", result)
        if not row:
            raise RuntimeError(f"Timer join failed on {label}: {result!r}")
        saved, first, count, actual, ms = map(int, row.groups())
        station.result("SJ")
        if saved != hint or actual != channel:
            raise RuntimeError(f"Invalid channel after {label}")
        if station.name == "cedar" and (first != (hint or 1) or
                                        (hint == channel and count != 1) or
                                        (hint and hint != channel and count < 2)):
            raise RuntimeError(f"Unexpected scan order after {label}, first {first}, visits {count}")
        ap.command("L")
        station.command("U")
        scan = f", first {first}, visits {count}" if count else ""
        print(f"PASS  {station.name} {label}, hint {hint}, channel {actual}{scan}, "
              f"connect through DHCP {ms} ms, five pings", flush=True)

    join("cold", 6, 0)
    for i in range(2):
        station.command("SL")
        ap.command("E")
        join(f"manual light sleep {i + 1}", 6, 0)
    previous = 6
    for channel in (6, 1, 1, 6):
        station.port.write(b"SD\n")
        if station.wait() != b"SLEEP":
            raise RuntimeError("Missing deep sleep entry")
        start = time.monotonic()
        ap.command("E")
        if channel != previous:
            ap.command("Q")
            ap.command("o" if channel == 1 else "A", auth)
        # Observe the timer reset directly. Board.boot() would reset RTC state.
        if station.wait() != b"READY " + station.name.encode() or time.monotonic() - start < 1.8:
            raise RuntimeError("Unexpected deep sleep wake")
        station.command("p", auth)
        join("deep sleep" if channel == previous else "deep sleep after AP move", channel, previous)
        previous = channel
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")


def ap_downlink(ap, station, multicast):
    auth = profiles()
    ap.command("K8")
    ap.command("a", auth)
    station.command("m", auth)
    station.command("M0")
    station.command("C")
    ap.command("L")
    station.command("U")
    if multicast:
        ap_multicast(ap, station)
    else:
        ap_limit(ap, station)
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")


def ap_multicast(ap, station):
    original = member_snapshot(ap)
    for sleep in (False, True, False):
        station.command("M" if sleep else "M0")
        end = time.monotonic() + 4
        while time.monotonic() < end:
            before = member_snapshot(ap)
            if bool(before["asleep"]) == sleep:
                break
            time.sleep(0.1)
        else:
            raise RuntimeError("Missing stock client power-save transition")
        station.port.write(b"TGm\n")
        if station.wait() != b"LISTENING":
            raise RuntimeError("Stock receiver did not join the IP multicast group")
        ap.command("TGm")
        if station.wait() != b"GROUP 8":
            raise RuntimeError("Missing IP multicast datagrams")
        station.result("TGm")
        after = member_snapshot(ap)
        acked = after["acked"] - before["acked"]
        buffered = after["buffered"] - before["buffered"]
        tim = after["tim"] - before["tim"]
        print(f"Multicast 8/8, sleep {int(sleep)}, {acked} unicast ACKs, "
              f"{buffered} buffered, {tim} TIM beacons", flush=True)
        if (acked < 8 or after["association"] != original["association"] or after["drops"] or
                (sleep and (not buffered or not tim))):
            raise RuntimeError("Missing per-client multicast delivery evidence")
    print("PASS  Per-client IP multicast through both station power transitions", flush=True)


def ap_limit(ap, station):
    original = member_snapshot(ap)
    for cap in (0, 1, 0):
        cmd = f"TL{cap}"
        station.port.write(cmd.encode() + b"\n")
        if station.wait() != b"LISTENING":
            raise RuntimeError("Downlink receiver did not start")
        ap.port.write(cmd.encode() + b"\n")
        stats = re.fullmatch(rb"RATE (\d+) (\d+) (\d+)", ap.wait())
        ap.result(cmd)
        report = re.fullmatch(rb"RECEIVED (\d+)", station.wait())
        station.result(cmd)
        if not stats or not report:
            raise RuntimeError("Missing downlink measurements")
        limited, acked, airtime = map(int, stats.groups())
        count = int(report[1])
        print(f"Cap {8 * cap} kbit/s, {count}/16 received, {limited} limited, "
              f"{acked} ACKs, estimated airtime {airtime} us", flush=True)
        expected = 4 <= count <= 7 if cap else count == 16
        if not airtime or acked < count or limited + count != 16 or not expected:
            raise RuntimeError("Downlink cap or delivery check failed")
        if member_snapshot(ap)["association"] != original["association"]:
            raise RuntimeError("Association changed while changing the downlink cap")
    print("PASS  Per-client downlink cap and recovery without reconnect", flush=True)


def ap_timing(ap, station):
    def beacons():
        stats = {}
        ap.command("T2", stats=stats)
        return stats["traffic"]["beacons"]

    auth = profiles()
    ap.command("K8")
    ap.command("a", auth)
    start = time.monotonic()
    station.command("m", auth)
    station.command("C")
    ap.command("L")
    initial = member_snapshot(ap)
    if initial["clients"] != 1 or not initial["generation"]:
        raise RuntimeError("Missing initial group key")
    station.command("U")
    station.command("M")
    time.sleep(0.6)
    ap.command("PT")
    sample = member_snapshot(ap)
    if not sample["buffered"] or not sample["tim"] or sample["drops"]:
        raise RuntimeError("Missing sleep queue delivery")
    first = beacons()
    then = time.monotonic()
    sleeping = group_delivery(ap, station)
    station.command("M0")
    awake = group_delivery(ap, station)
    print(f"AP broadcasts received awake {awake}/8, maximum sleep {sleeping}/8", flush=True)
    if awake != 8:
        raise RuntimeError("Group delivery failed with continuous receive")
    while time.monotonic() - start < 70:
        sample = member_snapshot(ap)
        if sample["clients"] != 1 or initial["association"] != sample["association"]:
            raise RuntimeError("Station rejoined during AP timing test")
        if sample["generation"] != initial["generation"]:
            break
        time.sleep(1)
    elapsed = time.monotonic() - start
    count = beacons() - first
    tu = (time.monotonic() - then) / max(1, count) / 0.001024
    if not 195 <= tu <= 205 or not 58 <= elapsed < 70 or sample["generation"] != initial["generation"] + 1:
        raise RuntimeError(f"Unexpected beacon interval or group key change at {elapsed:.1f}s, {tu:.1f} TU")
    station.command("U")
    if group_delivery(ap, station) != 8:
        raise RuntimeError("Broadcast loss after periodic group rekey")
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  {count} beacons, mean {tu:.1f} TU, DTIM 3, rekey at {elapsed:.1f}s, "
          "broadcast and unicast on the original association", flush=True)


def burst_snapshot(station):
    stats = {}
    station.command("T6", stats=stats)
    return {key: value for group in stats.values() for key, value in group.items()}


def burst_delta(before, after):
    """Compare the same station counters for ESP-IDF and Linux traffic sources."""
    keys = ("delivered", "rx_ampdu", "netif_drops", "rx_skipped", "rx_nomem", "sta_tx",
            "ht_acked", "tx_ba_acked", "sta_failed", "sta_waits", "sta_drops", "buffered", "naps",
            "sta_wait_timeouts", "sta_nomem", "netif_nomem", "sta_retries", "collisions", "timeouts")
    # Some older test images omit the breakdown of skips or sleep timing.
    keys += tuple(k for k in ("rx_skip_bar", "rx_skip_timeout", "missed", "off_us", "wake_failed", "tim_retries")
                  if k in before and k in after)
    return {key: after[key] - before[key] for key in keys}


def burst_report(before, after, delta):
    text = ", ".join(f"{key} {value}" for key, value in delta.items())
    # Active agreements are a bit mask, not an increasing counter.
    if "tx_ba_active" in before and "tx_ba_active" in after:
        text += f", TX BA mask {before['tx_ba_active']:#x} -> {after['tx_ba_active']:#x}"
    return text + f", peak wait {after['sta_wait_peak_us']} us"


def station_history(station):
    fields = ("us", "join", "events", "channel", "ps", "reason", "queue", "tx", "delivered",
              "retries", "unconfirmed", "tx_timeouts", "collisions", "waits", "wait_timeouts",
              "queue_drops", "netif_drops", "no_memory", "rx_skipped", "naps", "missed", "peak_us")
    station.port.write(b"TR\n")
    station.port.flush()
    header = re.fullmatch(rb"HISTORY (\d+) (\d+) ([01]) (\d+)", station.wait())
    if not header or int(header[1]) > 128:
        raise RuntimeError("Invalid station history header")
    count, overwritten, frozen, mask = map(int, header.groups())
    records = []
    for _ in range(count):
        values = station.wait().split()
        if (len(values) != len(fields) + 1 or values[0] != b"RECORD" or
                not all(v.isdigit() for v in values[1:])):
            raise RuntimeError("Invalid station history entry")
        row = dict(zip(fields, map(int, values[1:])))
        if (not row["events"] or (records and row["us"] < records[-1]["us"]) or
                bool(row["events"] & mask) != bool(frozen and len(records) == count - 1)):
            raise RuntimeError("Station history is out of order or missed its trigger")
        records.append(row)
    station.result("TR")
    if frozen and not records:
        raise RuntimeError("Station history froze without retaining the trigger")
    return records, overwritten, frozen, mask


def recorder(ap, station):
    for trial in (1, 2):
        station.command("TRD")
        auth = profiles()
        ap.command("A", auth)
        station.command("T", auth)
        station.command("M0")
        station.command("s")
        station.command("C")
        ap.command("L")
        station.command("U")
        station.command("D")
        ap.command("E")
        station.command("Q")
        ap.command("Q")
        saved = station_history(station)
        records, overwritten, frozen, mask = saved
        if (not frozen or mask != 4 or saved != station_history(station) or
                not all(r["join"] == trial for r in records) or
                not any(r["delivered"] for r in records) or records[-1]["reason"] != 8 or
                (not overwritten and (records[0]["events"] != 1 or
                                      not any(r["events"] & 2 for r in records)))):
            raise RuntimeError("Expected a retained join, traffic and disconnect with reason 8")
        print(f"PASS  Trigger held {len(records)} records through Wi-Fi stop on join {trial}")
    station.command("TR0")
    if station_history(station) != ([], 0, 0, 0):
        raise RuntimeError("Rearming did not clear the station history")


def report_incident(station):
    records, overwritten, frozen, _ = station_history(station)
    if not records:
        raise RuntimeError("No station activity recorded during the burst")
    print(f"History retained {len(records)}, overwritten {overwritten}, frozen {frozen}")
    if frozen:
        for row in records[-4:]:
            print("Station sample", " ".join(f"{k}={v}" for k, v in row.items() if v), flush=True)


class BluetoothProbe:
    def __init__(self, protocol, activity, initiator=None):
        self.status_line = re.compile(protocol.encode() + rb" (\d+) (\d+) (\d+)")
        self.protocol = protocol
        self.activity = activity
        self.initiator = initiator

    def endpoints(self, server, client):
        # Regular cycles and HT bursts have opposite defaults. A requested
        # client must initiate the link and supply the verified echo count.
        return (client, server) if self.initiator is server else (server, client)

    def status(self, board):
        board.port.write(b"@R\n")
        match = self.status_line.fullmatch(board.wait())
        board.result("@R")
        if not match or int(match[1]) != 1 or int(match[3]):
            raise RuntimeError(f"{board.name} lost {self.protocol} traffic, status {match and match.groups()}")
        return int(match[2])

    def start(self, server, client):
        suffix = secrets.token_hex(5).encode()
        listener, initiator = self.endpoints(server, client)
        listener.command("@P", suffix)
        initiator.command("@C", suffix)
        return self.progress(server, client)

    def progress(self, server, client):
        server, client = self.endpoints(server, client)
        self.status(server)
        return self.status(client)

    def check_burst(self, server, client, before):
        completed = self.progress(server, client) - before
        print(f"{self.activity} during trial {completed}", flush=True)
        if completed < 5:
            raise RuntimeError(f"{self.protocol} stalled during HT traffic")

    def continues(self, server, client, seconds=4):
        # A connected flag can outlive a stalled controller until its
        # supervision timeout. Require continued application progress.
        last = self.progress(server, client)
        for _ in range(seconds):
            time.sleep(1)
            current = self.progress(server, client)
            if current - last < 3:
                raise RuntimeError(f"{self.protocol} stopped making progress")
            last = current
        return last


BLE = BluetoothProbe("BLE", "BLE reads")
CLASSIC = BluetoothProbe("CLASSIC", "L2CAP echoes")


class LinuxClassic(BluetoothProbe):
    def __init__(self, station, peer):
        super().__init__("CLASSIC", "L2CAP echoes")
        self.station = station
        self.peer = peer

    def expect(self, pattern):
        import select
        if not select.select([self.peer.stdout], [], [], 20)[0]:
            raise RuntimeError("Linux Bluetooth peer timed out")
        match = re.fullmatch(pattern, self.peer.stdout.readline().strip())
        if not match:
            raise RuntimeError("Linux Bluetooth peer did not respond as expected")
        return match

    def start(self, server, client):
        address = self.expect(r"CONTROLLER ([0-9a-f]{12})")[1]
        suffix = secrets.token_hex(5)
        self.station.command("@P", (suffix + address).encode())
        self.peer.stdin.write("06:" + ":".join(re.findall("..", suffix)) + "\n")
        self.peer.stdin.flush()
        self.expect("CONNECTED")
        return self.progress(server, client)

    def progress(self, server, client):
        # Only the station runs Bluetooth. The AP is a Wi-Fi-only control.
        if self.peer.poll() is not None:
            raise RuntimeError("Linux Bluetooth peer exited during the test")
        return self.status(self.station)


def classic_ssh_host(value):
    if not re.fullmatch(r"[a-zA-Z0-9_][a-zA-Z0-9_.@-]*", value):
        raise argparse.ArgumentTypeError("expected an SSH host or user@host")
    return value


@contextmanager
def bluetooth_link(case, station, ssh, initiator=None):
    if not ssh:
        if initiator is not None:
            yield BluetoothProbe(CLASSIC.protocol, CLASSIC.activity, initiator)
        else:
            yield CLASSIC if case.startswith("classic") else BLE
        return

    import shlex
    import subprocess
    code = Path(__file__).with_name("classic_linux.py").read_text()
    command = ["ssh", "-T", "-o", "BatchMode=yes", "-o", "ForwardAgent=no",
               "-o", "ClearAllForwardings=yes", "-o", "ConnectTimeout=6",
               "-o", "ServerAliveInterval=5", "-o", "ServerAliveCountMax=2",
               "--", ssh, shlex.join(["python3", "-I", "-u", "-c", code])]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as peer:
        try:
            yield LinuxClassic(station, peer)
        finally:
            try:
                # Allow the final echo and the targeted BlueZ disconnect
                # to finish before the board's reset drops the radio.
                output, _ = peer.communicate(timeout=12)
            except subprocess.TimeoutExpired:
                peer.kill()
                peer.communicate()
                raise RuntimeError("Linux Bluetooth peer did not stop")
            # Keep the independent L2CAP result even when the Wi-Fi
            # check raised an exception. Preserve the original failure.
            verified = re.fullmatch(r"VERIFIED ([1-9]\d*)", output.strip())
            if not peer.returncode and verified:
                print(f"Linux verified {verified[1]} numbered echoes", flush=True)
        if peer.returncode or not verified:
            raise RuntimeError("Linux Bluetooth peer did not confirm the echoes")


def coexist(ap, station, link, case):
    def start_wifi():
        auth = profiles()
        ap.command("A", auth)
        # The stock-to-stock control must use the reference AP profile
        # and limit the stock station to HT20 on the same channel.
        station.command("p" if station.name == "idf" else "T", auth)
        station.command("M0")
        station.command("s")
        station.command("C")
        ap.command("L")

    bluetooth_first = "-first" in case or "-idle" in case
    if bluetooth_first:
        first = link.start(ap, station)
        start_wifi()
    else:
        start_wifi()
        first = link.start(ap, station)

    if "-idle" in case:
        # Pings refresh the station's inactivity deadline even when it
        # misses beacons. Leave Wi-Fi quiet past the six-second timeout.
        link.continues(ap, station, seconds=8)
        station.command("TK")
        station.command("U")
        station.command("TK")
        station.command("D")
        ap.command("E")
        station.command("Q")
        ap.command("Q")
        last = link.continues(ap, station)
        print(f"PASS  Wi-Fi retained its lease and answered after eight idle seconds, "
              f"{last - first} {link.activity} through shutdown", flush=True)
        return

    if "-stop" in case:
        # Isolate shutdown from traffic loss on a simultaneous Wi-Fi link.
        link.continues(ap, station)
        station.command("D")
        # The AP may miss the deauthentication frame under contention.
        # The regular cycle test checks peer departure separately.
        station.command("Q")
        last = link.continues(ap, station)
        ap.command("Q")
        print(f"PASS  {last - first} {link.activity} across station shutdown", flush=True)
        return

    for trial in range(2):
        before = link.progress(ap, station)
        station.command("U")
        ap.command("P")
        station.command("U")
        station.command("TK")
        after = link.progress(ap, station)
        if after - before < 3:
            raise RuntimeError(f"Too few {link.activity} during Wi-Fi traffic")
        print(f"Wi-Fi cycle {trial + 1}, {after - before} {link.activity} during pings", flush=True)
        station.command("D")
        ap.command("E")
        for board in ((station, ap) if not trial else (ap, station)):
            board.command("Q")
            last = link.continues(ap, station)
        if not trial:
            start_wifi()

    print(f"PASS  {last - first} {link.activity} across two Wi-Fi cycles, "
          f"{link.protocol if bluetooth_first else 'Wi-Fi'} started first", flush=True)


def check_agreements(stats, both):
    required = (1 << 0) | (1 << 5) | (1 << 6)
    active = stats["tx_ba_active"]
    confirmed = stats["tx_ba_confirmed"]
    if active & confirmed & required != required:
        raise RuntimeError(f"Missing TX Block ACKs on TID 0, 5 or 6, active {active:#04x}, confirmed {confirmed:#04x}")
    summary = f"TX active {active:#04x}, confirmed {confirmed:#04x}"
    if both:
        required = (1 << 0) | (1 << 5)
        active = stats["rx_ba_active"]
        received = stats["rx_ba_received"]
        if active & received & required != required:
            raise RuntimeError(f"Missing RX aggregates on TID 0 or 5, active {active:#04x}, received {received:#04x}")
        summary += f", RX active {active:#04x}, delivered {received:#04x}"
    return summary


def priority_train(ap, station, operations):
    for op in operations:
        sender, receiver = (ap, station) if op.startswith("TR") else (station, ap)
        receiver.port.write(op.encode() + b"\n")
        time.sleep(0.15)
        if op == "TW":
            sender.port.write(b"TW\n")
        else:
            sender.command(op)
        for board in ((sender, receiver) if op == "TW" else (receiver,)):
            mask = re.fullmatch(rb"PRIORITY (\d+)", board.wait())
            if not mask or int(mask[1]) != 255:
                raise RuntimeError(f"Missing priority at {board.name}, mask {mask and mask[1]}")
            board.result(op)


def ap_agreements(ap, required):
    ap.port.write(b"TBA\n")
    report = re.fullmatch(rb"APBA (\d+) (\d+) (\d+)", ap.wait())
    if not report:
        raise RuntimeError("Missing SoftAP receive agreement statistics")
    ap.result("TBA")
    active, received, count = map(int, report.groups())
    if active & received & required != required or not count:
        raise RuntimeError(f"Expected AP receive mask {required:#04x}, got {active:#04x} active, "
                           f"{received:#04x} delivered, {count} aggregate members")
    return f"AP RX active {active:#04x}, delivered {received:#04x}, {count} members"


def ap_tx_agreements(ap, required):
    ap.port.write(b"TBT\n")
    report = re.fullmatch(rb"APTX (\d+) (\d+) (\d+) (\d+)", ap.wait())
    if not report:
        raise RuntimeError("Missing SoftAP transmit agreement statistics")
    ap.result("TBT")
    active, confirmed, acked, sent = map(int, report.groups())
    if active & confirmed & required != required or not 0 < acked <= sent or sent % 2:
        raise RuntimeError(f"Expected AP transmit mask {required:#04x}, got {active:#04x} active, "
                           f"{confirmed:#04x} confirmed, {acked}/{sent} aggregate members")
    return f"AP TX active {active:#04x}, confirmed {confirmed:#04x}, {acked}/{sent} members"


def service_snapshot(ap):
    ap.port.write(b"TU\n")
    fields = re.fullmatch(rb"UAPSD (\d+) (\d+) (\d+) (\d+) (\d+)", ap.wait())
    ap.result("TU")
    if not fields:
        raise RuntimeError("Missing AP U-APSD counters")
    return dict(zip(("mask", "triggers", "releases", "nulls", "depth"), map(int, fields.groups())))


def uapsd(ap, station, legacy):
    auth = profiles()
    ap.command("A", auth)
    station.command("8", auth)
    station.command("s")
    station.command("C")
    ap.command("L")
    station.command("U")
    # Let post-DHCP multicast and address announcements finish before
    # measuring a quiet station. Local sends legitimately end power save.
    time.sleep(4)
    station.command("M")
    end = time.monotonic() + 5
    while True:
        time.sleep(0.15)
        start = member_snapshot(ap)
        before = burst_snapshot(station)
        if (start["asleep"] and before.get("naps")) or time.monotonic() >= end:
            break
    mask = before.get("uapsd")
    if not start["asleep"] or not before.get("naps") or mask is None or bool(mask) == legacy:
        raise RuntimeError(f"Unexpected U-APSD negotiation or sleep state, mask {mask}")
    if not legacy:
        first = service_snapshot(ap)
        if mask != first["mask"]:
            raise RuntimeError("U-APSD masks disagree")
    # Four datagrams per listen interval, two per service period.
    # A mixed mask also exercises the other ACs through legacy wakeup.
    scheduled = 0
    for tid, bit in ((6, 1), (5, 2), (1, 4), (0, 8)):
        if mask & bit:
            scheduled += 8
        priority_train(ap, station, [f"TR{tid}S"])
        time.sleep(0.3)
    after = burst_snapshot(station)
    last = member_snapshot(ap)
    delivered = after["service_frames"] - before["service_frames"]
    ended = after["service_ends"] - before["service_ends"]
    triggered = after["triggers"] - before["triggers"]
    if (last["association"] != start["association"] or last["drops"] != start["drops"] or
            after["naps"] <= before["naps"] or after["netif_drops"] != before["netif_drops"] or
            delivered < scheduled or ended < scheduled // 2 or triggered < scheduled // 2 or
            after["service_wakes"] != before["service_wakes"]):
        raise RuntimeError(f"Expected {scheduled} scheduled deliveries, got {delivered}, "
                           f"{triggered} triggers, {ended} completions, "
                           f"{after['service_wakes'] - before['service_wakes']} recoveries")
    if legacy:
        if triggered or delivered or ended:
            raise RuntimeError("Station triggered against a legacy AP")
    else:
        final = service_snapshot(ap)
        if (final["depth"] or final["releases"] - first["releases"] < scheduled or
                final["triggers"] - first["triggers"] < scheduled // 2):
            raise RuntimeError(f"Unexpected AP delivery counters {first} to {final}")
    station.command("M0")
    station.command("U")
    station.command("TK")
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")
    print(f"PASS  32 downlink packets on four ACs, U-APSD mask {mask:#x}, "
          f"{delivered} service frames, {triggered} triggers, {ended} EOSP", flush=True)


def fragments(ap, station, stock=None):
    def counts():
        ap.port.write(b"TF\n")
        report = re.fullmatch(rb"FRAG (\d+)", ap.wait())
        if not report:
            raise RuntimeError("Missing SoftAP reassembly count")
        ap.result("TF")
        return int(report[1]), burst_snapshot(station)["reassembled"]

    auth = profiles()
    ap.command("A", auth)
    profile = "S" if station is stock else "T" if ap is stock else "8"
    station.command(profile, auth)
    if station is not stock:
        station.command("s")
    station.command("C")
    ap.command("L")
    station.command("M0")
    station.command("U")
    if stock:
        sender = ap if station is stock else station
        sender.port.write(b"TFT\n")
        report = re.fullmatch(rb"THRESHOLD (\d+)", sender.wait())
        if not report or not 256 <= int(report[1]) <= 1553:
            raise RuntimeError("Enable transmit fragmentation below 1554 bytes on the CedarMAC sender")
        sender.result("TFT")
        op = "TR" if station is stock else "TB"
        priority_train(ap, station, [op + tid for tid in ("0", "0L", "5L", "6L")])
        station.command("U")
        station.command("D")
        ap.command("E")
        for board in (station, ap):
            board.command("Q")
        role = "station" if station is stock else "SoftAP"
        print(f"PASS  ESP-IDF {role} received 24 full-size CCMP packets at threshold {int(report[1])}",
              flush=True)
        return
    before = counts()
    priority_train(ap, station, ["TB0", "TR0"])
    if before != counts():
        raise RuntimeError("Short UDP payloads unexpectedly used fragmentation")
    priority_train(ap, station, ["TB0L", "TR0L", "TB5L", "TR5L", "TB6L", "TR6L"])
    received = tuple(n - old for n, old in zip(counts(), before))
    if received != (24, 24):
        raise RuntimeError(f"Expected 24 reassembled packets per receiver, observed {received}")
    station.command("U")
    print("PASS  24 fragmented 1500-byte IPv4 packets each way over CCMP, short packets intact",
          flush=True)


def priorities(ap, station, case):
    auth = profiles()
    stock = case.endswith("-idf")
    amsdu = case in ("amsdu", "amsdu-cedar")
    wide = case.startswith("ap-ht40")
    ap_ba = wide or case.startswith("ap-ampdu")
    if wide:
        ap.command("W4")
        if case != "ap-ht40-mixed":
            station.command("W4")
    ap.command("A", auth)
    profile = "8" if ap.name == "cedar" else "T"
    if stock:
        profile = "S"
    station.command(profile, auth)
    if not stock:
        station.command("s")
    station.command("C")
    ap.command("L")
    station.command("M0")
    station.command("U")
    if not stock:
        before = burst_snapshot(station)
    # Start with best effort, video and voice on the same association.
    # Interleave a fourth priority after the first round. An AP can
    # decline it without disturbing the other three.
    multi = ap_ba or case in ("multi-ba", "multi-ba-both")
    both = wide or case in ("multi-ba-both", "ap-ampdu-both", "ap-ampdu-both-idf")
    operations = ["TB0", "TB5", "TB6", "TB1"] if multi else ["TD" if amsdu else "TW"]
    if both:
        operations.extend(["TR0", "TR5", "TR6", "TR1"])
    # Exercise both short members and complete 1,500-byte IPv4 packets.
    train = operations * 4
    if both and ap_ba:
        train = operations * 2 + [op + "L" for op in operations] * 2
    if case == "ap-ht40-narrow":
        priority_train(ap, station, train[:16])
        station.command("WN")
        ap.command("WC")
        station.command("WC")
        priority_train(ap, station, train[16:])
    else:
        priority_train(ap, station, train)
    if stock:
        summary = ap_agreements(ap, 0x23)
    else:
        after = burst_snapshot(station)
        if (after["ht_acked"] <= before["ht_acked"] or
                any(after[key] != before[key] for key in ("sta_drops", "netif_drops", "rx_nomem"))):
            raise RuntimeError("Priority traffic needs HT confirmations and no handoff or reorder drops")
        if multi:
            summary = check_agreements(after, both)
            if ap_ba:
                summary += ", " + ap_agreements(ap, 0x61)
        station.command("TK")
    if ap_ba and both:
        summary += ", " + ap_tx_agreements(ap, 0x21)
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")
    if multi:
        print(f"PASS  {32 * len(operations)} datagrams with concurrent Block ACKs, {summary}", flush=True)
    elif amsdu:
        pairs = after["tx_amsdu"] - before["tx_amsdu"]
        if not 0 < pairs <= 16:
            raise RuntimeError(f"Expected paired station traffic, saw {pairs} A-MSDUs")
        receiver = "CedarMAC" if ap.name == "cedar" else "ESP-IDF"
        print(f"PASS  32 datagrams on TID 5, {pairs} A-MSDUs submitted to the {receiver} AP", flush=True)
    else:
        print("PASS  32 station datagrams on eight QoS TIDs delivered to the ESP-IDF AP", flush=True)


def burst_count(value, burst_size=6):
    count = int(value)
    if not 12 <= count <= 1200 or count % burst_size:
        raise argparse.ArgumentTypeError(f"expected a multiple of {burst_size} between 12 and 1200")
    return count


def ap_burst_report(ap, requests=120):
    # Allow for 60 requests/s, the last modem nap and UART delivery.
    line = ap.wait(timeout=max(22, requests / 60 + 5))
    report = re.fullmatch(rb"BURST (\d+) (\d+)(?: (\d+) ([01]+))?", line)
    if not report or int(report[1]) != requests:
        raise RuntimeError(f"Reference AP did not submit {requests} requests in time: {report and report[1]}")
    joined, left, _, count = ap.result("PB")
    if joined != 1 or left:
        raise RuntimeError("Station disconnected during the burst")
    summary = f"AP waits {int(report[2])}"
    if report[3] is None:
        # Older reference images only reported submissions and waits.
        if requests != 120 or count > requests:
            raise RuntimeError("Expected a receipt map for this burst")
    else:
        peak = int(report[3])
        missing = [i for i, seen in enumerate(report[4]) if seen == ord("0")]
        if (len(report[4]) != requests or count + len(missing) != requests or
                not max(1, len(missing)) <= peak <= requests):
            raise RuntimeError("AP receipt map or peak outstanding count disagrees with replies")
        summary += f", peak unanswered {peak}"
        if missing:
            summary += f", missing sequences {missing}"
    return count, summary


def start_burst_station(station, auth, listen_interval, channel):
    station.report_ba = station.name == "cedar"
    if channel != 6:
        station.command(f"HC{channel}")
    # Both AP fixtures use network 5. The eight-beacon profile names
    # differ because the stock image normally connects to network 4.
    profile = "T" if listen_interval == 10 else ("p" if station.name == "idf" else "S")
    print(f"HT20 station listen interval {listen_interval} beacons, channel {channel}", flush=True)
    station.command(profile, auth)


def ht_bursts(ap, station, rx_window=None, link=None, history=False, listen_interval=10, channel=6, requests=120):
    auth = profiles()
    if channel != 6:
        ap.command(f"HC{channel}")
    ap.command("A", auth)
    stock = station.name == "idf"
    start_burst_station(station, auth, listen_interval, channel)
    station.command("M0")
    station.command("s")
    station.command("C")
    ap.command("L")
    station.command("U")  # Prime both ARP tables and negotiate Block ACK.
    if link:
        link.start(station, ap)
    failures = []
    for policy in (0, 2, 2, 0):
        station.command("M" if policy else "M0")
        time.sleep(1.25)
        if history:
            station.command("TRF")
        before = None if stock else burst_snapshot(station)
        if link:
            last = link.progress(station, ap)
        ap.port.write(b"PB\n" if requests == 120 else f"PB{requests}\n".encode())
        count, ap_report = ap_burst_report(ap, requests)
        time.sleep(0.15)
        if link:
            link.check_burst(station, ap, last)
        if stock:
            station.command(f"TV{policy}")
            print(f"HT20 {'max' if policy else 'off'} {count}/{requests}, {ap_report}", flush=True)
            if count != requests:
                failures.append((policy, count))
            continue
        after = burst_snapshot(station)
        if history:
            report_incident(station)
        if (after["policy"] != policy or after["effective"] != policy or
                after["channel"] != channel or after["secondary"]):
            raise RuntimeError("Association, requested power save mode or HT20 channel changed")
        delta = burst_delta(before, after)
        window = after["rx_ba_window"]
        print(f"HT20 {'max' if policy else 'off'} {count}/{requests}, RX window {window}, {ap_report}, " +
              burst_report(before, after, delta), flush=True)
        if rx_window is not None and window != rx_window:
            raise RuntimeError(f"Negotiated RX window {window}, expected {rx_window}")
        if (count != requests or not window or delta["rx_ampdu"] <= 0 or delta["tx_ba_acked"] <= 0 or
                delta["rx_nomem"] or delta["netif_drops"] or delta["sta_drops"] or
                (policy and (delta["naps"] <= 0 or delta["buffered"] <= 0)) or
                (not policy and delta["naps"])):
            failures.append((policy, count))
    station.command("TK")
    station.command("D")
    ap.command("E")
    station.command("Q")
    ap.command("Q")
    if link:
        link.continues(station, ap)
    if failures:
        raise RuntimeError(f"HT20 delivery, aggregation or sleep check failed in {failures}")
    print(f"PASS  {requests * 4} unique mixed-size HT20 echoes with sleep off and maximum modem sleep", flush=True)


def diagnostics(cedar, reference):
    for board in (cedar, reference):
        board.diagnostics()
    for ap, station in ((cedar, reference), (reference, cedar)):
        auth = profiles()
        ap.command("A", auth)
        station.command("S", auth)
        station.command("C")
        ap.command("L")
        station.command("U")
        ap.diagnostics("ap")
        station.diagnostics("station")
        station.command("U")
        station.command("D")
        ap.command("E")
        for board in (station, ap):
            board.command("Q")
            board.diagnostics()
        print(f"PASS  {ap.name} AP and {station.name} station, statistics, cleanup and live traffic",
              flush=True)


def run(cedar, reference, case, country_code=None, wifi_device=None, rx_window=None, classic_ssh=None,
        history=False, listen_interval=10, channel=6, requests=120, classic_client=None):
    initiator = {"station": cedar, "ap": reference, None: None}[classic_client]
    try:
        if case == "fast-retry":
            fast_retries(reference, cedar)
            fast_retries(cedar, reference)
            return
        cedar.boot()
        reference.boot()
        print("Both Wi-Fi test applications are ready", flush=True)
        if case == "country":
            country(reference, cedar, country_code)
            country(cedar, reference, country_code)
        if case == "power":
            transmit_power(cedar, reference)
            transmit_power(reference, cedar)
        if case == "carrier":
            carrier_sense(reference, cedar)
            carrier_sense(cedar, reference)
        if case == "pmf":
            protected_link(reference, cedar)
            protected_link(cedar, reference)
        if case in ("owe", "owe-station"):
            protected_link(reference, cedar, "y", "q", "Enhanced Open (OWE)")
        if case in ("owe", "owe-ap"):
            protected_link(cedar, reference, "y", "q", "Enhanced Open (OWE)")
        if case in ("wpa3", "wpa3-station"):
            protected_link(reference, cedar, "1", "5", "WPA3 SAE hunting-and-pecking")
            protected_link(reference, cedar, "2", "6", "WPA3 SAE hash-to-element")
            protected_link(reference, cedar, "3", "7", "WPA3 preferred on a transition network")
            protected_link(reference, cedar, "3", "9", "WPA2 PSK on a transition network")
            protected_link(reference, cedar, "4", "d", "WPA2 with PMF disabled on a transition network")
        if case in ("wpa3", "wpa3-ap"):
            protected_link(cedar, reference, "1", "5", "WPA3 SAE hunting-and-pecking")
            protected_link(cedar, reference, "2", "6", "WPA3 SAE hash-to-element")
            protected_link(cedar, reference, "3", "7", "WPA3 required on a transition network")
            protected_link(cedar, reference, "4", "d", "WPA2 with PMF disabled on a transition network")
        if case == "wpa3-cache":
            sae_cache(reference, cedar)
        if case == "wpa3-stress":
            sae_restarts(reference, cedar)
        if case == "offchannel":
            offchannel(reference, cedar)
            offchannel(cedar, reference)
        if case == "offchannel-repeat":
            offchannel(reference, cedar, repeat=True)
        if case == "disconnect":
            disconnect_after_sleep(reference, cedar)
        if case in ("light-sleep", "light-sleep-idf"):
            light_sleep(reference, cedar)
        if case in ("wake", "wake-light-sleep"):
            wake_windows(reference, cedar, light=case == "wake-light-sleep")
        if case == "wake-idf":
            wake_windows(cedar, reference)
        if case in ("all", "ap"):
            single(cedar, reference)
        if case == "hidden-ap":
            single(cedar, reference, True)
        if case in ("all", "hidden"):
            single(reference, cedar, True)
        if case == "live-roles":
            live_roles(cedar, reference)
        if case == "ap-start-events":
            for board in (reference, cedar):
                ap_start_events(board)
        if case == "security-sort":
            security_selection(reference, cedar, wifi_device)
        if case == "strongest":
            single(reference, cedar, hidden=True, strongest=True)
            single(cedar, reference, strongest=True)
        if case == "csa":
            channel_switch(cedar, reference)
        if case == "csa-cedar":
            channel_switch(reference, cedar)
        if case in ("roam", "roam-busy", "ft"):
            for cross_channel in (False, True):
                roam(reference, cedar, cross_channel, ft=case == "ft", busy=case == "roam-busy")
        if case == "ft-sae":
            roam(reference, cedar, False, ft=True, moves=3, sae=True)
        if case == "roam-repeat":
            for ft in (False, True):
                roam(reference, cedar, True, ft=ft, moves=6)
        if case in ("ft-idf", "ft-stress"):
            reference_ft(cedar, reference, stress=case == "ft-stress")
        if case == "ft-btm":
            assisted_transition(reference, cedar, query=True)
            assisted_transition(reference, cedar, query=False)
        if case == "mbo":
            mbo(reference, cedar)
        if case == "mbo-idf":
            mbo(cedar, reference)
        if case == "measurements":
            measurements(reference, cedar)
        if case == "measurements-idf":
            measurements(cedar, reference)
        if case == "rrm":
            reports(reference, cedar)
        if case == "rrm-idf":
            reports(cedar, reference)
        if case == "btm":
            transitions(reference, cedar)
        if case == "btm-idf":
            transitions(cedar, reference)
        if case in ("all", "combined"):
            combined(cedar, reference)
        if case == "vendor":
            vendor(cedar, reference)
            vendor(reference, cedar)
        if case in ("timer", "timer-idf"):
            timer_reconnect(reference, cedar)
        if case in ("ap-limit", "ap-multicast"):
            ap_downlink(cedar, reference, case == "ap-multicast")
        if case in ("uapsd", "uapsd-legacy"):
            uapsd(reference, cedar, case == "uapsd-legacy")
        if case == "ap-timing":
            ap_timing(cedar, reference)
        if case in ("ble", "ble-first", "classic", "classic-first", "classic-idf", "classic-first-idf",
                    "classic-stop", "classic-stop-idf", "classic-idle", "classic-idle-idf"):
            with bluetooth_link(case, cedar, classic_ssh, initiator) as link:
                coexist(reference, cedar, link, case)
        if case == "fragments":
            fragments(reference, cedar)
        if case == "fragments-idf":
            fragments(reference, cedar, reference)
            fragments(cedar, reference, reference)
        if case in ("wmm", "amsdu", "amsdu-cedar", "multi-ba", "multi-ba-both", "ap-ampdu", "ap-ampdu-both",
                    "ap-ht40", "ap-ht40-mixed", "ap-ht40-narrow"):
            priorities(reference, cedar, case)
        if case in ("ap-ampdu-idf", "ap-ampdu-both-idf", "ap-ht40-idf"):
            priorities(cedar, reference, case)
        if case in ("ht-burst", "ht-burst-idf"):
            ht_bursts(reference, cedar, rx_window, history=history, listen_interval=listen_interval,
                      channel=channel, requests=requests)
        if case in ("ble-burst", "classic-burst", "classic-burst-idf"):
            with bluetooth_link(case, cedar, classic_ssh, initiator) as link:
                ht_bursts(reference, cedar, link=link, history=history, listen_interval=listen_interval,
                          channel=channel, requests=requests)
        if case == "recorder":
            recorder(reference, cedar)
        if case == "stats":
            diagnostics(cedar, reference)
        if case == "netif":
            for _ in range(2):
                cedar.command("NI")
                diagnostics(cedar, reference)
        if case == "quality":
            link_quality(cedar, reference)
        if case == "key-split":
            key_split(cedar, reference)
        if case == "ibss":
            ibss(cedar, reference)
        if case == "peer-stats":
            peer_stats(cedar, reference)
        if case in ("multi-scan", "scan-connect"):
            scan_join(reference, cedar, case == "scan-connect")
        if case == "ofdm":
            ofdm(cedar, reference)
            ofdm(reference, cedar)
    finally:
        # A reset drops RAM-only settings and leaves each test app idle.
        for board in (cedar, reference):
            if board.ready:
                board.port.rts = True
        time.sleep(0.15)
        for board in (cedar, reference):
            if board.ready:
                board.port.rts = False


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cedar", default="/dev/ttyUSB0")
    parser.add_argument("--reference", default="/dev/ttyUSB1")
    parser.add_argument("--case", choices=("ap", "hidden-ap", "hidden", "combined", "vendor", "live-roles",
                                           "ap-start-events", "stats", "netif", "quality", "peer-stats",
                                           "ht-burst", "ht-burst-idf", "recorder", "wmm", "amsdu", "amsdu-cedar",
                                           "uapsd", "uapsd-legacy", "fragments", "fragments-idf",
                                           "multi-ba", "multi-ba-both", "ap-ampdu", "ap-ampdu-idf",
                                           "ap-ampdu-both", "ap-ampdu-both-idf",
                                           "ap-ht40", "ap-ht40-idf", "ap-ht40-mixed", "ap-ht40-narrow",
                                           "ap-limit", "ap-multicast", "ap-timing", "key-split", "ibss",
                                           "multi-scan", "scan-connect", "ofdm", "strongest", "security-sort", "fast-retry",
                                           "timer", "timer-idf", "ble", "ble-first", "ble-burst",
                                           "classic", "classic-first", "classic-burst", "classic-stop", "classic-idle",
                                           "classic-idf", "classic-first-idf", "classic-burst-idf", "classic-stop-idf",
                                           "classic-idle-idf",
                                           "country", "power", "carrier", "pmf",
                                           "owe", "owe-station", "owe-ap",
                                           "wpa3", "wpa3-station", "wpa3-ap", "wpa3-cache", "wpa3-stress", "offchannel",
                                           "offchannel-repeat", "disconnect", "light-sleep", "light-sleep-idf",
                                           "wake", "wake-idf", "wake-light-sleep", "csa", "csa-cedar",
                                           "roam", "roam-busy", "roam-repeat", "mbo", "mbo-idf", "measurements", "measurements-idf",
                                           "rrm", "rrm-idf", "btm", "btm-idf",
                                           "ft", "ft-sae", "ft-idf", "ft-stress", "ft-btm", "all"),
                        default="all")
    parser.add_argument("--country-code", help="local two-letter country for --case country")
    parser.add_argument("--wifi-device", help="idle Linux NetworkManager Wi-Fi adapter for --case security-sort")
    classic = parser.add_mutually_exclusive_group()
    classic.add_argument("--classic-ssh", type=classic_ssh_host,
                         help="use a Linux Classic client over SSH instead of Bluetooth on the AP")
    classic.add_argument("--classic-client", choices=("station", "ap"),
                         help="board initiating L2CAP (default AP for bursts, station for other Classic tests)")
    parser.add_argument("--rx-window", type=int, help="require this negotiated RX window in --case ht-burst")
    parser.add_argument("--listen-interval", type=int, choices=(8, 10),
                        help="station listen interval in beacons for a paired HT20 burst (default 10)")
    parser.add_argument("--channel", type=int, choices=(1, 6, 11),
                        help="paired HT20 burst channel (default 6)")
    parser.add_argument("--count", type=burst_count, help="requests per HT20 trial in groups of six (default 120)")
    parser.add_argument("--history", action="store_true", help="freeze the station recorder on burst failures")
    args = parser.parse_args()
    bursts = ("ht-burst", "ble-burst", "classic-burst")
    if args.history and args.case not in bursts:
        parser.error("--history needs a burst test with a CedarMAC station")
    if args.case not in (*bursts, "classic-burst-idf", "ht-burst-idf"):
        if any(v is not None for v in (args.listen_interval, args.channel, args.count)):
            parser.error("--listen-interval, --channel and --count require a paired HT20 burst test")
    if (args.classic_ssh or args.classic_client) and not args.case.startswith("classic"):
        parser.error("--classic-ssh and --classic-client require a Classic case")
    if args.rx_window is not None and (args.case != "ht-burst" or not 1 <= args.rx_window <= 32):
        parser.error("--rx-window needs --case ht-burst and a value between 1 and 32")
    if args.case == "security-sort" and not args.wifi_device:
        parser.error("specify --wifi-device for --case security-sort")
    if args.case == "country" and not re.fullmatch(r"[A-Z]{2}", args.country_code or ""):
        parser.error("specify your local two-letter --country-code for --case country")
    if Path(args.cedar).resolve() == Path(args.reference).resolve():
        parser.error("choose two distinct ports")
    with ExitStack() as stack:
        def board(port, name):
            return Board(stack.enter_context(serial.Serial(port, 115200, timeout=0.25,
                                                            exclusive=True)), name)
        paired = ("fragments", "amsdu-cedar", "uapsd", "uapsd-legacy", "ap-ampdu", "ap-ampdu-both",
                  "ap-ht40", "ap-ht40-mixed", "ap-ht40-narrow",
                  "csa-cedar", "roam", "roam-busy", "roam-repeat", "mbo", "measurements", "rrm", "btm", "ft", "ft-sae", "ft-btm", "ibss")
        peer = "cedar" if args.case in paired else "idf"
        stock_pair = ("light-sleep-idf", "timer-idf", "ht-burst-idf", "classic-idf", "classic-first-idf",
                      "classic-burst-idf", "classic-stop-idf", "classic-idle-idf")
        first = "idf" if args.case in stock_pair else "cedar"
        run(board(args.cedar, first), board(args.reference, peer), args.case, args.country_code,
            args.wifi_device, args.rx_window, args.classic_ssh, args.history, args.listen_interval or 10,
            args.channel or 6, args.count or 120, args.classic_client)


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        sys.exit(str(error))
