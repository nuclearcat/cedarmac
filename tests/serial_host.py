#!/usr/bin/env python3
"""Exercise the serial milestones without a board or pyserial."""
from collections import Counter
from contextlib import redirect_stderr, redirect_stdout
import argparse
import csv
import errno
from io import BytesIO, StringIO
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import MagicMock, Mock, patch

from serial_test import monitor
from classic_linux import client as classic_client, connect as classic_connect
from softap_serial import Check
from serial_lines import read_port
from monitor_serial import verify as verify_counts
from espnow_pair import Board, SIZES, pair
from espnow_openwrt import Router, exchange as openwrt_exchange
from espnow_checks import delivery as now_delivery, schedule as now_schedule, search as now_search
from footprint.run import summary as footprint_summary, trial as footprint_trial
from wifi_pair import (Board as WifiBoard, BLE, CLASSIC, LinuxClassic, ap_agreements, ap_burst_report,
                       ap_tx_agreements, bluetooth_link, burst_count, burst_report, check_agreements, check_sleep_steps, coexist,
                       fast_retries, ht_bursts, roam, scan_join, sleep_snapshot, station_history, window_timing)
from wpa3_station import results as sae_results, send_profile
from radio_pair import Radio, rates as check_radio_rates, run as run_radio


class Log:
    def __init__(self, lines):
        self.lines = iter(lines)

    def reset_input_buffer(self):
        pass

    def readline(self):
        return next(self.lines).encode()


class Console(Log):
    name = "test board"

    def __init__(self, lines):
        super().__init__(lines)
        self.received = bytearray()

    def write(self, data):
        self.received.extend(data)
        return len(data)

    def flush(self):
        pass


def check_sae_console():
    name, phrase = b"example name", b"a test phrase"
    ready = "W3 READY RAM 1"
    checks = ["W3 LEASE 1", "W3 REPLIES 1 10", "W3 LEASE 2", "W3 REPLIES 2 10", "W3 PASS"]
    output = StringIO()
    with patch("wpa3_station.time.sleep"), redirect_stdout(output):
        board = Console([ready, phrase.decode(), *checks])
        send_profile(board, name, phrase)
        assert board.received[:8] == b"01000c0d"
        assert bytes.fromhex(board.received[8:].decode()) == name + phrase
        sae_results(board)
        other = Console(["WIRE READY cedar"])
        with patch("wpa3_station.time.monotonic", side_effect=[1, 11]):
            try:
                send_profile(other, name, phrase)
                raise AssertionError("accepted unexpected test app")
            except RuntimeError:
                assert not other.received
        for invalid in (checks[:2] + checks[-1:], ["W3 LEASE 1", "W3 REPLIES 1 9"],
                        ["W3 FAIL 201"], [ready], ["W3 " + phrase.decode()]):
            try:
                sae_results(Log(invalid))
                raise AssertionError("accepted incomplete WPA3 proof")
            except RuntimeError as error:
                assert phrase.decode() not in str(error)
    assert phrase.decode() not in output.getvalue() and phrase.hex() not in output.getvalue()
    print("PASS  Private WPA3 serial test gates USB writes, redacts input and checks two complete leases")


check_sae_console()


@patch("espnow_openwrt.time.sleep", lambda _: None)
@patch("espnow_openwrt.secrets.randbelow", lambda _: 0)
def check_openwrt_now():
    def trial(rx, status, reply):
        port = Console(["PAIR COMMAND 0", "PAIR COMMAND 0", "PAIR RX " + rx,
                        "PAIR COMMAND 0", "PAIR TX " + status, "PAIR COMMAND 0"])
        board = Board(port, "idf")
        board.channel = 6
        process = Mock(stdin=BytesIO())
        chunks = [b"MONITOR shared 1\nREA", b"DY 020102030405\nQUEUED 4\n", reply]
        with patch("espnow_openwrt.os.read", side_effect=chunks), \
             patch("espnow_openwrt.select.select", return_value=([1], [], [])), \
             redirect_stdout(StringIO()) as out:
            openwrt_exchange(board, Router(process), 1, [4])
        assert process.stdin.getvalue() == b"01244b6e\n"
        assert port.received == b"C01\nB020102030405\nT020004\nD\n"
        return out.getvalue()

    good = b"RX 0227486d\n"
    assert "0/1 ESP32 sends ACKed" in trial("1 1 4 0", "0", good)
    assert "1/1 ESP32 sends ACKed" in trial("1 1 4 0", "1", good)
    for rx, reply in [("0 1 4 0", good), ("1 1 4 1", good), ("1 1 4 0", b""),
                      ("1 1 4 0", b"RX 0227486c\n"), ("1 1 4 0", b"QUEUED 4\n")]:
        try:
            trial(rx, "1", reply)
        except RuntimeError:
            continue
        raise AssertionError("OpenWrt accepted a missing or incorrect application delivery")
    print("PASS  OpenWrt ESP-NOW requires both payloads and counts MAC ACKs separately")


check_openwrt_now()


@patch("footprint.run.time.sleep", lambda _: None)
def check_footprint():
    station = ["READY station 4 1", "HEAP before 150 145 120", "HEAP started 120 115 95",
               "LINK -52", "HEAP joined 80 70 60", "UDP 8 1990 0", "UDP 16 4800 0",
               "TCP 4000000 4000000", "HEAP traffic 75 45 50", "LINK -51",
               "HEAP joined 80 45 60", "PASS"]
    sender = ["READY ap 1", "LISTEN", "OFFER 8 2000 3000000", "OFFER 16 4800 3000000",
              "STREAM 4000000", "PASS"]

    def console(lines):
        return Console(["FOOT " + s for s in lines])

    sta, ap = console(station), console(sender)
    result = footprint_trial(sta, ap)
    assert sta.received == ap.received and len(sta.received) == 41
    assert sta.received.decode().strip() not in str(result)
    assert result["udp8"]["offered_mbps"] == 6.4 and result["udp8"]["loss_pct"] == 0.5
    assert result["tcp"]["mbps"] == 8 and result["traffic"]["minimum"] == 45
    second = dict(result, udp8=dict(result["udp8"], sent=2500, received=2500, offered_mbps=8))
    with redirect_stdout(StringIO()) as report:
        footprint_summary([result, second])
    assert "lost 10/4500 (0.22%), 500 sender rejections" in report.getvalue()
    for old, bad in [(0, "READY stock 11"), (1, "HEAP before 100 145 90"),
                     (5, "UDP 8 2500 0"), (7, "TCP 3999999 4000000"), (9, "PASS")]:
        sta, ap = console(station[:old] + [bad]), console(sender)
        try:
            footprint_trial(sta, ap)
            raise AssertionError("invalid paired benchmark accepted")
        except RuntimeError:
            if old <= 1:
                assert not sta.received and not ap.received
    print("PASS  Paired benchmark distinguishes sender drops, validates heap, TCP totals and reconnect")


check_footprint()


def reached(lines, expect="ht", **options):
    with patch("serial_test.time.sleep"), redirect_stdout(StringIO()):
        try:
            monitor(Log(lines), expect, 1, "wpa2", **options)
        except StopIteration:
            return False
    return True


boot = ["cedarmac: ESP32 station test"]
join = ["cedarmac: Found test", "cedarmac: WPA2 keys installed", "cedarmac: Associated, requesting DHCP"]
ht = ["cedarmac: HT20 negotiated, AP MCS mask 0xff"]
tx = ["cedarmac: HT TX acknowledged MCS3"]
rx = ["cedarmac: HT RX delivered MCS0, 20 MHz, long GI"]
dhcp = ["wifi-test: DHCP address test"]
ping = ["wifi-test: Gateway ping received 3 of 3 replies"]
assert reached(boot + join + ht + tx + rx + dhcp)
assert reached(boot + join + ["cedarmac: HT40 negotiated, AP MCS mask 0xff"] + tx + rx + dhcp)
assert reached(boot + join + ht + rx + dhcp + ping + tx)
assert reached(boot + join + dhcp + ping, "ping")
assert not reached(boot + join + ht + tx + rx)
assert not reached(boot + join + ht + dhcp + ping)
assert not reached(boot + join + ht + tx + dhcp + ping)
assert not reached(boot + join + tx + rx + dhcp + ping)
assert not reached(boot + join + ht + tx + ["cedarmac: Link lost, resuming scan"] + join + ht + rx + dhcp)
print("PASS  Serial HT proof requires DHCP, acknowledged TX and delivered RX on the same link")

found = "cedarmac: Found test on channel 11 via probe response, probes 11, scan 1625 ms, beacons 0"
connection = join[1:] + dhcp + ping
assert reached(boot + [found] + connection, "ping", require_probe=True)
assert not reached(boot + [found], "beacons")
assert reached(boot + [found.replace("beacons 0", "beacons 2")], "beacons")
assert reached(boot + [found, "cedarmac: First beacon after probe response"], "beacons")
assert reached(boot + join, "beacons")
for prefix in ([found.replace("probe response", "beacon")], [found.replace("probes 11", "probes 0")],
               [found.replace("channel 11", "channel 13")], [found, join[0]],
               [found, "cedarmac: No reply, resuming scan"], [found, "cedarmac: Key negotiation failed"]):
    try:
        reached(boot + prefix + connection, "ping", require_probe=True)
    except RuntimeError as error:
        assert 'probe response' in str(error)
    else:
        raise AssertionError("Probe check accepted an unrelated discovery")
print("PASS  Serial probe proof ties a response on a probed channel to the current association")


def scan_wait(ms, elapsed=None, off=None):
    if elapsed is None:
        elapsed = ms * 1000 + 900
    if off is None:
        off = ms * 1000 - 800
    return f"cedarmac: Scan wait, backoff {ms} ms, elapsed {elapsed} us, PHY off {off} us"


waits = [scan_wait(ms) for ms in (1000, 2000, 4000, 8000, 8000)]
assert reached(boot + waits, "scan-sleep")
assert not reached(boot + waits[:-1], "scan-sleep")
assert not reached(waits + boot + waits[:2], "scan-sleep")
for bad in ([scan_wait(1000, off=0)], [scan_wait(1000, off=1_001_000)],
            [scan_wait(1000, elapsed=1_100_000)], [scan_wait(1000, off=800_000)],
            ["cedarmac: Scan wait"], [scan_wait(0)], waits[:2] + [scan_wait(2000)],
            waits[:4] + [scan_wait(16000)], waits[:2] + join, waits[:2] + boot):
    try:
        reached(boot + bad, "scan-sleep")
    except RuntimeError:
        pass
    else:
        raise AssertionError("Scan sleep check accepted a broken schedule or premature join")
print("PASS  Serial scan sleep checks actual PHY-off time and two waits at the retry cap")

assert reached(boot + waits[:2] + join + dhcp + ping, "ping", require_scan_sleep=True)
assert reached(boot + waits + [found] + connection, "ping", require_scan_sleep=True, require_probe=True)
assert not reached(boot + waits + join, "dhcp", require_scan_sleep=True)
for bad in (join, waits[:1] + join, waits[:2] + join[1:], join + waits + join):
    try:
        reached(boot + bad + dhcp, "dhcp", require_scan_sleep=True)
    except RuntimeError as error:
        assert "scan waits" in str(error)
    else:
        raise AssertionError("Scan recovery check accepted early or missing discovery")
print("PASS  Serial scan recovery requires two waits before discovery and the requested connection check")


def ap_reached(lines, reconnect=False, **requirements):
    check = Check(reconnect=reconnect, **requirements)
    with redirect_stdout(StringIO()):
        return any(check.accept(f"cedarmac-ap: {line}") for line in lines)


ready = ["Ready WPA2-CCMP, channel 6, limit 4, DHCP server active", "Beacons 98, probe replies 3"]
connected = ["Client 1 authenticated", "Client 1 associated", "Client 1 online"]
leased = ["DHCP lease issued"]
page = ["Served local test page"]
first = ready + connected + leased + page
assert ap_reached(first)
assert not ap_reached(ready + connected + page)
assert not ap_reached(ready + connected[:-1] + leased + page)
assert not ap_reached(ready + connected + leased + ["Client 1 left"] + page)
assert not ap_reached(first + page, reconnect=True)
assert ap_reached(first + ["Client 1 left"] + connected + page, reconnect=True)
qos = ["Client 1 acknowledged QoS data, TID 0, 24.0 Mbit/s"]
with_qos = ready + connected + leased + qos + page
assert ap_reached(with_qos, require_wmm=True)
assert not ap_reached(first, require_wmm=True)
assert not ap_reached(ready + connected + leased + [qos[0].replace("1", "2")] + page,
                      require_wmm=True)
assert not ap_reached(with_qos + connected + page, reconnect=True, require_wmm=True)
assert ap_reached(with_qos + connected + qos + page, reconnect=True, require_wmm=True)
print("PASS  SoftAP WMM serial test requires a fresh QoS ACK from the associated client")
ht_tx = ["Client 1 HT20 TX acknowledged MCS3"]
ht_rx = ["Client 1 HT20 RX delivered MCS7"]
ht_first = with_qos[:-1] + ht_tx + ht_rx + page
assert ap_reached(ht_first, require_ht=True)
for missing in (ht_rx, ht_tx, ht_tx + [ht_rx[0].replace("1", "2")], ht_rx + ["Client 1 HT20 TX acknowledged MCS8"]):
    assert not ap_reached(with_qos[:-1] + missing + page, require_ht=True)
    assert not ap_reached(ht_first + connected + qos + missing + page, reconnect=True, require_ht=True)
print("PASS  SoftAP HT20 checks require ACK and delivered data on the same association")
for bad in (["DMA error flags"], ["Brownout"], ["Ready open, channel 6, limit 4, DHCP server active"],
            ready + ready, ready + ["wifi-test: CedarMAC for ESP32"]):
    try:
        ap_reached(bad)
    except RuntimeError:
        pass
    else:
        raise AssertionError("SoftAP check accepted a fault, restart or wrong security")
with patch("serial_lines.time.monotonic", side_effect=[1, 1.5, 2]):
    assert list(read_port(Log(["one"]), 1)) == ["one"]
print("PASS  SoftAP serial checks require authorization, lease, HTTP and a distinct reconnect")


def dual_reached(lines):
    check = Check(require_station=True)
    with redirect_stdout(StringIO()):
        return any(check.accept(line) for line in lines)


uplink = ["cedarmac: Found test on channel 6 via beacon, probes 0",
          "cedarmac: Associated, requesting DHCP", "wifi-test: DHCP address test",
          "wifi-test: Gateway ping received 3 of 3 replies"]
downlink = ["cedarmac-ap: " + line for line in first]
assert dual_reached(uplink + downlink)
assert dual_reached(downlink[:2] + uplink[:3] + downlink[2:] + uplink[3:])
assert not dual_reached(downlink + uplink)
assert not dual_reached(uplink[:-1] + downlink)
assert not dual_reached(uplink[:2] + uplink[3:] + downlink)
for invalid in ([uplink[0].replace("channel 6", "channel 7")] + uplink[1:],
                uplink + ["cedarmac: Link lost (code 0), resuming scan"], uplink + uplink):
    try:
        dual_reached(invalid + downlink)
    except RuntimeError:
        pass
    else:
        raise AssertionError("AP/STA check missed a channel mismatch or a station reconnect")
print("PASS  AP/STA serial check requires same-channel station DHCP during the HTTP test")


def status(cycles, off, elapsed, buffered):
    return [f"cedarmac: PS status cycles {cycles}, off {off} ms of {elapsed} ms, "
            f"buffered {buffered}, local 1, missed 0, failed 0"]


lease = boot + join + ["wifi-test: DHCP address 192.0.2.42, mask 255.255.255.0"]
initial = status(16, 2100, 5000, 2)
queued = status(60, 10000, 15000, 5)
active = status(100, 18000, 25000, 10)
asleep = status(149, 26000, 35000, 10)
with patch("serial_test.probe_sleep") as probe:
    assert not reached(lease + status(0, 0, 5000, 0), "sleep")
    assert not reached(boot + join + initial + active + asleep, "sleep")
    probe.assert_not_called()
    assert reached(lease + initial + queued + active + asleep, "sleep")
    probe.assert_called_once_with("192.0.2.42", 1.15)
    assert not reached(lease + initial + queued + active, "sleep")
    assert not reached(lease + initial + active + status(100, 18000, 35000, 10), "sleep")
    assert not reached(lease + initial + status(70, 9000, 25000, 2) +
                       status(110, 18000, 35000, 2), "sleep")
    for line in ("cedarmac: Link lost, resuming scan", "cedarmac: DMA error flags", "cedarmac: Found test"):
        try:
            reached(lease + initial + [line] + active + asleep, "sleep")
        except RuntimeError:
            pass
        else:
            raise AssertionError("Sleep check accepted a broken association")
print("PASS  Sleep proof needs DHCP, buffered traffic, continuing PHY cycles and a stable link")


def timed(policy, listen, longest, elapsed=(5000, 25000, 35000)):
    lines = lease + [f"cedarmac: Modem sleep {policy}, beacon interval 100 TU, listen interval {listen}"]
    for i, ms in enumerate(elapsed):
        line, = status(2 + i * 3, ms // 2, ms, i)
        lines.append(line + f", DTIM 2, policy {policy}, listen {listen}, longest {longest} us")
    return lines


with patch("serial_test.probe_sleep") as probe:
    assert reached(timed("min", 10, 195500), "sleep", sleep_policy="min", listen_interval=10)
    assert reached(timed("max", 1, 93000), "sleep", sleep_policy="max", listen_interval=1)
    assert reached(timed("max", 10, 1014000), "sleep", sleep_policy="max", listen_interval=10)
    probe.assert_called_with("192.0.2.42", 1.15)
    assert not reached(timed("max", 10, 195500), "sleep", sleep_policy="max")
    assert not reached(timed("max", 60, 4905000), "sleep", sleep_policy="max")
    assert reached(timed("max", 60, 4905000, (5000, 65000, 75000)), "sleep", sleep_policy="max")
    probe.assert_called_with("192.0.2.42", 4.9152 + 0.12)
    for bad in (timed("min", 10, 195500), timed("max", 1, 93000),
                timed("max", 10, 2010000), lease + initial + active + asleep):
        try:
            reached(bad, "sleep", sleep_policy="max", listen_interval=10)
        except RuntimeError:
            pass
        else:
            raise AssertionError("Sleep check accepted missing or inconsistent timing")
print("PASS  Serial sleep checks verify policy, interval, measured nap length and long probe spacing")


def clocks(count, low, radio, high, minimum=40, active=1):
    # IDF pads the numeric CPU frequency to three columns before the M.
    return ["Lock stats:", "Name Type Arg Active Total_count Time(us) Time(%)",
            f"cedarmac        APB_FREQ_MAX    0      {active}         {count}       800000   30%",
            "Mode stats:", "Mode      CPU_freq    Time(us)    Time(%)",
            f"APB_MIN   {minimum:<3}M        {low}      50%",
            f"APB_MAX   80 M        {radio}      40%",
            f"CPU_MAX   160M        {high}      10%"]


first_clocks = clocks(4, 2000000, 1000000, 500000)
later_clocks = clocks(20, 15000000, 5000000, 1000000, active=0)
with patch("serial_test.probe_sleep"):
    assert reached(lease + initial + first_clocks + active + later_clocks + asleep,
                   "sleep", require_dfs=True)
    for bad in ([], first_clocks, later_clocks[3:], clocks(4, 3000000, 2000000, 900000),
                clocks(5, 2000000, 2000000, 900000), clocks(5, 1500000, 2000000, 900000),
                clocks(5, 3000000, 1000000, 900000), clocks(5, 3000000, 2000000, 500000),
                clocks(5, 3000000, 2000000, 900000, minimum=160),
                clocks(5, 3000000, 2000000, 900000, active=2)):
        try:
            reached(lease + initial + first_clocks + active + bad + asleep, "sleep", require_dfs=True)
        except RuntimeError:
            pass
        else:
            raise AssertionError("DFS check accepted stale counters or an invalid lock or clock")
print("PASS  DFS proof needs fresh time in all three modes and repeated radio APB lock acquisitions")


def sleeps(success, rejected):
    return ["Sleep stats:", f"light_sleep_counts:{success}  light_sleep_reject_counts:{rejected}"]


with patch("serial_test.probe_sleep"):
    baseline = lease + initial + sleeps(4, 2) + active
    assert reached(baseline + sleeps(15, 3) + asleep, "sleep", require_light_sleep=True)
    for bad in ([], first_clocks, ["SLEEP 40 M 9000000 50%"], sleeps(4, 2), sleeps(4, 10),
                sleeps(3, 2), sleeps(10, 1), sleeps(5, 2) + sleeps(1, 0) + sleeps(10, 3)):
        try:
            reached(baseline + bad + asleep, "sleep", require_light_sleep=True)
        except RuntimeError:
            pass
        else:
            raise AssertionError("CPU sleep check accepted stale, rejected or reset counters")
    try:
        reached(boot + sleeps(0, 0) + lease[1:] + initial + active + sleeps(5, 0) + asleep,
                "sleep", require_light_sleep=True)
    except RuntimeError:
        pass
    else:
        raise AssertionError("CPU sleep check accepted a counter from before DHCP")
print("PASS  CPU sleep proof requires successful light sleep entries during the current traffic test")

snapshot = sleeps(4, 1) + ["WIRE SLEEP 2"]
assert sleep_snapshot(WifiBoard(Log(snapshot), "cedar"), 2) == (4, 1)
for bad in (snapshot[2:], snapshot[:2] + ["WIRE SLEEP 3"], ["WIRE RESULT 259 0 0 0 0 0"]):
    try:
        sleep_snapshot(WifiBoard(Log(bad), "cedar"), 2)
    except RuntimeError:
        pass
    else:
        raise AssertionError("Accepted a missing or out-of-order sleep snapshot")

held = [(19, 0)] * 7
idle = held[:3] + [(23, 0), (23, 1), (29, 2), (29, 2)]
assert check_sleep_steps(held, True) == ([0] * 6, 0)
assert check_sleep_steps(idle, False) == ([0, 0, 4, 0, 6, 0], 2)
for blocked, samples in ((True, idle), (False, idle[:6]), (False, held), (False, idle[:5] + [(23, 4)] * 2),
                         (False, held[:4] + idle[4:]), (False, idle[:5] + [(29, 0)] * 2),
                         (False, [(17, 0)] + idle[1:]), (False, held[:2] + [(20, 0)] + idle[3:]),
                         (False, idle[:6] + [(30, 2)]), (False, idle[:4] + [(20, 1)] + idle[5:])):
    try:
        check_sleep_steps(samples, blocked)
    except RuntimeError:
        pass
    else:
        raise AssertionError("Incorrect CPU sleep window accepted in the two-board test")
print("PASS  Two-board sleep proof checks idle, downlink and both wake locks independently")

start = "wifi-test: CedarMAC for ESP32"
sample = "wifi-test: Monitor counts mgmt 4, ctrl 0, data 5, misc 0"
more = sample.replace("data 5", "data 6")
assert verify_counts([start, sample, sample, more]) == (4, 6)
for bad in ([], [sample, more], [start, sample, sample], [start, sample, start, more],
            [start, more, sample], [start, sample, more.replace("ctrl 0", "ctrl 1")],
            [start, sample, "DMA error flags", more], [start, *boot, sample, more]):
    try:
        verify_counts(bad)
    except RuntimeError:
        pass
    else:
        raise AssertionError("passive receiver check accepted invalid counts or network startup")
print("PASS  Monitor serial check requires fresh counters with the default filter and no network startup")


def check_now_reports():
    offline = ["PAIR DELIVERY 1 1 0 501", "PAIR DELIVERY 1 7 6 37000",
               "PAIR DELIVERY 2 0 0 36950", "PAIR COMMAND 0"]
    with redirect_stdout(StringIO()):
        now_delivery(Board(Console(offline), "cedar"), None, False)
        now_search(Board(Console(["PAIR SEARCH 0 11", "PAIR COMMAND 0"]), "cedar"), b"S", 0, 11)
        now_schedule(Board(Console(offline[1:]), "cedar"), None, "fifo")
        active = ["PAIR DELIVERY 0 2 1 6030", offline[1], offline[3]]
        now_schedule(Board(Console(active), "cedar"),
                     Board(Console(["PAIR RX 1 74 1 0"]), "cedar"), "independent")
    for mode, lines in (("fifo", active), ("independent", offline[1:]),
                        ("independent", active[:2] + ["PAIR COMMAND 1"])):
        try:
            now_schedule(Board(Console(lines), "cedar"), None, mode)
        except RuntimeError:
            continue
        raise AssertionError("Wrong ESP-NOW scheduling order or status accepted")
    try:
        now_delivery(Board(Console(offline), "cedar"), None, True)
    except RuntimeError as exc:
        assert "No ACK" in str(exc)
    else:
        raise AssertionError("Missed single-attempt ACK passed as an online delivery")
    for index, bad in ((0, "1 1 1 501"), (1, "1 7 6 34000"), (2, "2 1 0 36950"),
                       (2, "2 0 0 99"), (2, "not a report")):
        lines = offline.copy()
        lines[index] = "PAIR DELIVERY " + bad
        try:
            now_delivery(Board(Console(lines), "cedar"), None, False)
        except RuntimeError:
            continue
        raise AssertionError("Invalid retry counts or queue expiry accepted")
    print("PASS  ESP-NOW serial checks validate attempts, retry delays and expiry before DMA")


check_now_reports()


class Link:
    def __init__(self, role, number):
        self.role = role
        self.mac = b"02000000000" + str(number).encode()
        self.lines = [b"PAIR READY " + role.encode() + b" 2 6 " + self.mac]
        self.packets = 0
        self.rate = 0
        self.csi = None
        self.keys = []
        self.rx_ok = True
        self.broadcast = False
        self.broadcasts = 0
        self.custom = False
        self.oui_packets = 0

    def reset_input_buffer(self):
        pass

    def flush(self):
        pass

    def write(self, line):
        assert line.endswith(b"\n")
        self.lines.append(b"PAIR COMMAND 0")
        if line.startswith(b"C"):
            assert line == b"C0b\n" and not self.keys
        elif line.startswith(b"B"):
            assert line[1:13] == self.other.mac and len(line) in (14, 78)
            assert not self.broadcast and not self.custom
            self.keys.append(line[13:-1])
        elif line.startswith(b"G"):
            assert self.keys == [b""] and line == (b"G0\n" if self.broadcast else b"G1\n")
            self.broadcast = not self.broadcast
        elif line.startswith(b"O"):
            default = b"O0\n" if self.role == "cedar" else b"O2\n"
            assert not self.broadcast and line == (default if self.custom else b"O1\n")
            self.custom = not self.custom
        elif line.startswith(b"R"):
            self.rate = int(line[1:-1])
        elif line.startswith(b"I"):
            self.csi = int(line[1:-1])
        elif line.startswith(b"T"):
            ident = int(line[1:3], 16)
            n = int(line[3:-1], 16)
            self.packets += 1
            assert self.broadcast == self.other.broadcast
            assert self.custom == self.other.custom
            if self.custom:
                assert len(self.keys) in (1, 4) and n == SIZES[self.oui_packets % len(SIZES)]
                self.oui_packets += 1
            if self.broadcast:
                assert self.keys == [b""] and n == SIZES[self.broadcasts]
                self.broadcasts += 1
            self.lines.append(b"PAIR TX 1")
            if self.keys[-1] == self.other.keys[-1]:
                result = f"PAIR RX {int(self.rx_ok)} {ident} {n} {self.rate}"
                mode = self.other.csi
                if mode is not None:
                    lltf = mode in (1, 2, 4) and self.rate > 0
                    ht = mode in (1, 3, 4) and self.rate >= 2
                    result += f" {128 * (lltf + ht)}"
                self.other.lines.append(result.encode())
        else:
            assert line == b"D\n"

    def readline(self):
        return self.lines.pop(0) if self.lines else b""


with patch("espnow_pair.time.sleep"), patch("espnow_pair.time.monotonic",
        side_effect=(i * 0.25 for i in range(10000))), redirect_stdout(StringIO()) as console:
    first, second = Link("cedar", 1), Link("idf", 2)
    first.lines[0] = first.lines[0].replace(b" 6 ", b" 11 ")
    first.other, second.other = second, first
    left, right = Board(first, "cedar"), Board(second, "idf")
    pair(left, right, 4, rates=True, csi=True, broadcast=True, oui=True)
    assert first.broadcasts == second.broadcasts == len(SIZES)
    assert first.oui_packets == second.oui_packets == 2 * len(SIZES)
    assert not first.custom and not second.custom
    assert first.packets == 20 * len(SIZES) + 1
    assert second.packets == first.packets + 80
    assert not first.keys[0] and not second.keys[0]
    assert len(first.keys) == len(second.keys) == 4
    assert first.keys[1][32:] != first.keys[3][32:]
    for i, (x, y) in enumerate(zip(first.keys[1:], second.keys[1:]), 1):
        assert len(x) == len(y) == 64 and x[:32] == y[:32]
        assert (x == y) == (i != 2)
        for value in (x[:32], x[32:], y[32:]):
            assert value.decode() not in console.getvalue()
    assert first.mac.decode() not in console.getvalue() and second.mac.decode() not in console.getvalue()
    try:
        left.exchange(right, 1, 1470, 2)
    except RuntimeError as error:
        assert "unexpected PHY rate" in str(error)
    else:
        raise AssertionError("expected verification of the received PHY rate")
    first.rx_ok = False
    try:
        left.exchange(right, 1, 1470)
    except RuntimeError as error:
        assert "unexpected message" in str(error)
    else:
        raise AssertionError("radio acknowledgment alone cannot confirm application delivery")
    first, second = Link("cedar", 1), Link("idf", 2)
    first.other, second.other = second, first
    left, right = Board(first, "cedar"), Board(second, "idf")

    def miss_ack(token, size):
        if first.rate == 2 and size == 249:
            raise RuntimeError("missing acknowledgment")
        Board.send(left, token, size)

    with patch.object(left, "send", side_effect=miss_ack):
        try:
            pair(left, right, 1, rates=True)
        except RuntimeError as error:
            assert str(error) == "HT20 MCS0, cedar sending 249 bytes, missing acknowledgment"
        else:
            raise AssertionError("rate test accepted a missed acknowledgment")
    assert not first.broadcasts and not second.broadcasts
    left.broadcast = True
    with patch.object(left, "command"), patch.object(left, "wait", return_value=[b"0"]):
        try:
            left.send(1, 250)
        except RuntimeError as error:
            assert "broadcast failed" in str(error) and "ACK" not in str(error)
        else:
            raise AssertionError("failed broadcast was accepted")
print("PASS  ESP-NOW pair test binds fresh keys, checks data in both directions and hides identifiers")

for value in (0, 4294967295):
    assert Board(Log([f"PAIR AWAKE {value}"]), "cedar").interval_timestamp() == value
for invalid in ("", "-1", "4294967296", "22 23", "unknown"):
    try:
        Board(Log([f"PAIR AWAKE {invalid}"]), "cedar").interval_timestamp()
    except RuntimeError as error:
        assert "interval timestamp" in str(error)
    else:
        raise AssertionError("invalid interval timestamp accepted")
print("PASS  ESP-NOW interval reports accept only one 32-bit event timestamp")

with redirect_stdout(StringIO()):
    window_timing("cedar", 1, 20, b"WINDOWS 3902 102500 102405 101820 102415 102490")
    window_timing("idf", 2, 60, b"WINDOWS 9602 200240 200213 248000 200223 200239")
    for bad in (b"WINDOWS 0 102400 102400 102400 102400 102400",
                b"WINDOWS 20000 102400 102400 102400 102400 102400",
                b"WINDOWS 100 102400 102400 0 204800 102400",
                b"WINDOWS 500 102400 102400 102400 102400",
                b"RESULT 1 0 0 0 0 0"):
        try:
            window_timing("cedar", 1, 20, bad)
        except RuntimeError:
            pass
        else:
            raise AssertionError("accepted a missed window, late echo or invalid result")
    with patch.object(left, "command"), patch.object(left, "wait", return_value=[b"1"]):
        try:
            left.expect_asleep(right)
        except RuntimeError as error:
            assert "acknowledged" in str(error)
        else:
            raise AssertionError("application silence alone must not prove the radio slept")
print("PASS  ESP-NOW windows require individual deadlines, in-window replies and missing ACKs during gaps")


masks = {"tx_ba_active": 97, "tx_ba_confirmed": 97, "rx_ba_active": 33, "rx_ba_received": 33}
assert "TX active 0x61" in check_agreements(masks, False)
assert "RX active 0x21" in check_agreements(masks, True)
for name, mask in masks.items():
    for tid in range(8):
        if mask & (1 << tid):
            try:
                check_agreements({**masks, name: 255 ^ (1 << tid)}, True)
            except RuntimeError:
                pass
            else:
                raise AssertionError(f"missing TID {tid} in {name} accepted")
print("PASS  Concurrent Block ACK traffic needs active and confirmed TIDs in each direction")

ap = Mock()
for expected in (0x61, 0x23):
    ap.wait.return_value = b"APBA %d %d 79" % (expected, expected)
    assert "79 members" in ap_agreements(ap, expected)
    for report in (b"APBA 0 0 0", b"APBA 255 255 0", b"APBA 255 1 79", b"APBA 1 255 79"):
        ap.wait.return_value = report
        try:
            ap_agreements(ap, expected)
        except RuntimeError:
            pass
        else:
            raise AssertionError(f"missing AP agreement accepted in {report}")
print("PASS  SoftAP aggregation needs live agreements and delivery on the same three TIDs")

ap.wait.return_value = b"APTX 33 33 24 26"
assert "24/26 members" in ap_tx_agreements(ap, 0x21)
for report in (b"APTX 1 33 26 26", b"APTX 33 1 26 26", b"APTX 33 33 0 26",
               b"APTX 33 33 27 26", b"APTX 33 33 23 25"):
    ap.wait.return_value = report
    try:
        ap_tx_agreements(ap, 0x21)
    except RuntimeError:
        pass
    else:
        raise AssertionError(f"invalid AP transmit result accepted in {report}")
print("PASS  SoftAP downlink pairs require active TIDs, confirmed members and consistent totals")

ap = Mock()
ap.result.return_value = (1, 0, 0, 118)
ap.wait.return_value = b"BURST 120 2"
assert ap_burst_report(ap) == (118, "AP waits 2")
receipt = b"1" * 64 + b"00" + b"1" * 54
ap.wait.return_value = b"BURST 120 2 66 " + receipt
assert ap_burst_report(ap) == (118, "AP waits 2, peak unanswered 66, missing sequences [64, 65]")
for invalid in (b"1 " + receipt, b"121 " + receipt, b"66 " + receipt[1:], b"66 " + b"1" * 120):
    ap.wait.return_value = b"BURST 120 2 " + invalid
    try:
        ap_burst_report(ap)
    except RuntimeError:
        pass
    else:
        raise AssertionError("invalid AP burst report accepted")
print("PASS  Paired burst sequence map agrees with reply count and peak unanswered requests")

for valid in ("12", "120", "480", "1200"):
    assert burst_count(valid) == int(valid)
for invalid in ("-6", "0", "6", "1199", "1206"):
    try:
        burst_count(invalid)
    except argparse.ArgumentTypeError:
        pass
    else:
        raise AssertionError(f"accepted invalid HT20 request count {invalid}")
ap.wait.return_value = b"BURST 1200 5 84 " + b"1" * 1199 + b"0"
ap.result.return_value = (1, 0, 0, 1199)
assert ap_burst_report(ap, 1200) == (1199, "AP waits 5, peak unanswered 84, missing sequences [1199]")
ap.wait.assert_called_with(timeout=25)
for invalid in (b"BURST 1200 5", b"BURST 1200 5 84 " + b"1" * 1198 + b"0", b"BURST 120 0"):
    ap.wait.return_value = invalid
    try:
        ap_burst_report(ap, 1200)
    except RuntimeError:
        pass
    else:
        raise AssertionError("long burst accepted an incomplete report")
print("PASS  Both HT20 runners bound the trial size and the AP reports through sequence 1199")

with redirect_stdout(StringIO()) as output:
    station = WifiBoard(Log(["TX Block ACK requested for TID 0",
                             "log TX Block ACK TID 0, window 8, spacing code 1",
                             "TX Block ACK missing on TID 0, reverting to individual frames",
                             "TX Block ACK unrelated line", "WIRE READY cedar"]), "cedar")
    station.report_ba = True
    assert station.wait() == b"READY cedar"
assert output.getvalue().splitlines() == ["TX Block ACK requested for TID 0",
                                          "TX Block ACK TID 0, window 8", "TX Block ACK missing on TID 0"]
assert burst_report({"tx_ba_active": 1}, {"tx_ba_active": 0, "sta_wait_peak_us": 400}, {"sta_tx": 20}) == (
    "sta_tx 20, TX BA mask 0x1 -> 0x0, peak wait 400 us")
print("PASS  Burst reports distinguish active Block ACK masks and local fallback from per-trial counts")

with redirect_stdout(StringIO()) as output:
    mismatch = "Pair policy 0 channel 1 secondary 1 PHY 4 expected 0 channel 1"
    station = WifiBoard(Console(["Pair policy other", mismatch + " private text", "WIRE RESULT 259 0 0 0 0 5"]), "idf")
    try:
        station.command("TV0")
        raise AssertionError("accepted a stock policy or channel mismatch")
    except RuntimeError as error:
        assert "TV0 failed with 259" in str(error)
    assert output.getvalue().splitlines() == [mismatch]
print("PASS  Stock HT20 policy failures report only the observed and expected numeric settings")


def burst_samples(channel=6):
    samples = []
    for policy in (0, 2, 2, 0):
        samples += [Counter(), Counter(policy=policy, effective=policy, channel=channel, rx_ba_window=8,
                                       rx_ampdu=120, tx_ba_acked=80, naps=policy, buffered=policy)]
    return samples


for driver, short in (("cedar", "S"), ("idf", "p")):
    for interval, profile, channel in ((10, "T", 6), (8, short, 1), (10, "T", 11)):
        station, ap = Mock(), Mock()
        station.name = driver
        requests = 1200 if channel == 11 else 120
        ap.result.return_value = (1, 0, 0, requests)
        ap.wait.return_value = f"BURST {requests} 0 54 ".encode() + b"1" * requests
        with patch("wifi_pair.time.sleep"), patch("wifi_pair.burst_snapshot", side_effect=burst_samples(channel)), \
                redirect_stdout(StringIO()):
            ht_bursts(ap, station, listen_interval=interval, channel=channel, requests=requests)
        prefix = [] if channel == 6 else [f"HC{channel}"]
        for board, op in ((station, profile), (ap, "A")):
            assert [c.args[0] for c in board.command.call_args_list[:len(prefix) + 1]] == prefix + [op]
        checks = [c.args[0] for c in station.command.call_args_list if c.args[0].startswith("TV")]
        assert checks == (["TV0", "TV2", "TV2", "TV0"] if driver == "idf" else [])
        assert ap.port.write.call_count == 4
        assert all(c.args[0] == (b"PB1200\n" if requests == 1200 else b"PB\n")
                   for c in ap.port.write.call_args_list)
print("PASS  Paired HT20 trials use the requested channel and listen interval on both drivers")

with patch.dict("sys.modules", {"serial": Mock(), "dbus": Mock()}):
    import linux_burst

    for driver, host, interval, profile, channel in (("cedar", None, 10, "T", 6), ("cedar", "peer", 8, "S", 11),
                                                     ("idf", None, 8, "p", 1), ("idf", "peer", 10, "T", 6)):
        station = Mock()
        station.name = driver
        with patch.object(linux_burst, "wireless_ap") as ap, patch.object(linux_burst.socket, "socket"), \
                patch.object(linux_burst, "bluetooth_link") as client, \
                patch.object(linux_burst, "echo", return_value=0), patch("time.sleep"), \
                patch.object(linux_burst, "burst_snapshot", side_effect=burst_samples(channel)) as samples, \
                redirect_stdout(StringIO()):
            linux_burst.run(station, "wlan0", 120, listen_interval=interval, classic_ssh=host, channel=channel)
        assert ap.call_args.kwargs["channel"] == channel
        prefix = [] if channel == 6 else [f"HC{channel}"]
        assert [c.args[0] for c in station.command.call_args_list[:len(prefix) + 1]] == prefix + [profile]
        assert samples.call_count == (0 if driver == "idf" else 8)
        checks = [c.args[0] for c in station.command.call_args_list if c.args[0].startswith("TV")]
        assert checks == (["TV0", "TV2", "TV2", "TV0"] if driver == "idf" else [])
        if host:
            client.assert_called_once_with("classic-burst", station, host)
            link = client.return_value.__enter__.return_value
            link.start.assert_called_once_with(station, None)
            assert link.progress.call_count == link.check_burst.call_count == 4
            link.continues.assert_called_once_with(station, None)
            client.return_value.__exit__.assert_called_once()
        else:
            client.assert_not_called()
    with patch.object(linux_burst, "burst_snapshot", side_effect=burst_samples(6)), \
            patch.object(linux_burst, "echo", return_value=0), patch("time.sleep"):
        station = Mock()
        station.name = "cedar"
        try:
            linux_burst.trial(station, Mock(), 0, 120, False, channel=11)
        except RuntimeError as error:
            assert "channel changed" in str(error)
        else:
            raise AssertionError("Linux burst accepted the wrong HT20 channel")
    with patch.object(linux_burst, "wireless_ap"), patch.object(linux_burst.socket, "socket"), \
            patch.object(linux_burst, "echo", side_effect=[0, 1, 0, 0]) as send, \
            patch("time.sleep"), redirect_stdout(StringIO()):
        station = Mock()
        station.name = "idf"
        try:
            linux_burst.run(station, "wlan0", 120)
        except RuntimeError as error:
            assert "Missing traffic on ESP-IDF" in str(error)
        else:
            raise AssertionError("ESP-IDF control ignored a missing echo")
        assert send.call_count == 4 and station.command.call_args.args == ("Q",)
    with patch("sys.argv", ["linux_burst.py", "--wifi-device", "wlan0", "--idf", "port", "--history"]), \
            redirect_stderr(StringIO()) as errors:
        try:
            linux_burst.main()
        except SystemExit as error:
            assert error.code == 2 and "--history requires" in errors.getvalue()
        else:
            raise AssertionError("ESP-IDF control accepted a CedarMAC recorder request")
print("PASS  Stock HT20 controls verify each policy, report loss after all trials and reject recorder options")
print("PASS  Linux AP trials optionally check Classic progress during each burst and through shutdown")


@patch("time.sleep", lambda _: None)
def check_external():
    ssid, ap, key = b"private lab", bytes.fromhex("020102030405"), b"test key"
    ready, done = "WIRE READY cedar EXTERNAL HT20 RAM 1", "WIRE RESULT 0 0 0 0 0 0"
    with patch("getpass.getpass", side_effect=[ssid.decode(), ap.hex(":"), key.decode()]):
        assert linux_burst.private_profile() == (ssid, ap, key)
    for invalid in ((b"", ap, key), (ssid, ap, key[:7]), (ssid, ap, b"x" * 64),
                    (ssid, bytes(6), key), (ssid, b"\xff" * 6, key), (ssid + b"\0", ap, key)):
        board = Console([])
        try:
            linux_burst.start_external(WifiBoard(board, "cedar"), *invalid, 1, 10)
            raise AssertionError("accepted invalid profile")
        except RuntimeError:
            assert not board.received
    for first in ("WIRE READY cedar", "WIRE READY idf EXTERNAL HT20 RAM 1"):
        board = Console([first])
        try:
            linux_burst.start_external(WifiBoard(board, "cedar"), ssid, ap, key, 1, 10)
            raise AssertionError("sent private profile to unexpected firmware")
        except RuntimeError:
            assert not board.received
    for interval, name, password in ((1, ssid, key), (3, ssid, key), (8, b"x" * 32, b"Ab" * 32)):
        board = Console([ready, done])
        linux_burst.start_external(WifiBoard(board, "cedar"), name, ap, password, 11, interval)
        body = bytes([11, interval, len(name)]) + ap + name + password
        assert board.received == b"!" + body.hex().encode() + b"\n"
    with patch("sys.argv", ["linux_burst.py", "--wifi-device", "wlan0", "--listen-interval", "1"]), \
            redirect_stderr(StringIO()) as errors:
        try:
            linux_burst.main()
            raise AssertionError("temporary AP accepted an unsupported interval")
        except SystemExit as error:
            assert error.code == 2 and "8 and 10 beacons" in errors.getvalue()
    board = Console([ready, "WIRE " + key.hex()])
    try:
        linux_burst.start_external(WifiBoard(board, "cedar"), ssid, ap, key, 1, 10)
        raise AssertionError("accepted a bad profile result")
    except RuntimeError as error:
        assert key.hex() not in str(error) and key.decode() not in str(error)
    for invalid in (0, 0x7f000001, 0x08080808, 0xffffffff, 2**32):
        board = Console([f"WIRE LEASE {invalid} -49 020506070809", done])
        try:
            linux_burst.lease(WifiBoard(board, "cedar"))
            raise AssertionError("accepted an invalid test target")
        except RuntimeError:
            pass
    board = Console([ready, done, done, done, "WIRE LEASE 3232236802 -49 020506070809", done] + [done] * 13)
    with patch.object(linux_burst, "private_profile", return_value=(ssid, ap, key)), \
            patch.object(linux_burst, "wireless_ap") as local, \
            patch.object(linux_burst.socket, "socket") as socket, \
            patch.object(linux_burst, "echo", return_value=0) as send, \
            patch.object(linux_burst, "burst_snapshot", side_effect=burst_samples(1)), \
            redirect_stdout(StringIO()) as output:
        linux_burst.run(WifiBoard(board, "cedar"), None, 120, channel=1)
    assert not local.called and send.call_count == 4
    assert all(c.args[1:] == (6, 120) and c.kwargs["interval"] is None for c in send.call_args_list)
    sock = socket.return_value.__enter__.return_value
    sock.connect.assert_called_once_with(("192.168.5.2", 0))
    assert sock.setsockopt.called and not sock.bind.called
    assert board.received.endswith(b"\ns\nC\nHI\nU\nM0\nM\nM\nM0\nU\nTK\nD\nQ\n")
    for value in (ssid.decode(), key.decode(), key.hex(), ap.hex(), "192.168.5.2", "020506070809"):
        assert value not in output.getvalue()
    print("PASS  Private HT20 bursts gate credentials, pin the AP and use a local lease without starting an AP")


check_external()


def check_burst_size():
    base = ["linux_burst.py", "--external-ap", "--idf", "port", "--burst-size"]
    for size, count in ((3, 15), (4, 16), (6, 18), (12, 1200)):
        args = base + [str(size), "--count", str(count)]
        with patch("sys.argv", args), patch.object(linux_burst, "run") as run, \
                patch.object(linux_burst, "Board") as board, patch.object(linux_burst.serial, "Serial", MagicMock()):
            board.return_value.ready = False
            linux_burst.main()
            assert run.call_args.args[2] == count and run.call_args.kwargs["burst_size"] == size
    for args, message in ((["3", "--spaced"], "--spaced and --burst-size"),
                          (["4", "--count", "18"], "multiple of 4"),
                          (["12", "--count", "30"], "multiple of 12")):
        with patch("sys.argv", base + args), redirect_stderr(StringIO()) as errors:
            try:
                linux_burst.main()
                raise AssertionError("accepted a partial burst or conflicting spaced probes")
            except SystemExit as error:
                assert error.code == 2 and message in errors.getvalue()
    station = Mock()
    station.name = "cedar"
    with patch.object(linux_burst, "wireless_ap"), patch.object(linux_burst.socket, "socket"), \
            patch.object(linux_burst, "echo", return_value=0) as send, patch("time.sleep"), \
            patch.object(linux_burst, "burst_snapshot", side_effect=burst_samples()), redirect_stdout(StringIO()):
        linux_burst.run(station, "wlan0", 1200, burst_size=3)
    assert send.call_count == 4
    assert all(c.args[1:] == (3, 1200) and c.kwargs["interval"] is None for c in send.call_args_list)
    print("PASS  HT20 burst sizes keep the trial count and reject partial bursts and conflicting spaced probes")


check_burst_size()


def check_timing_csv():
    station = Mock(name="stock")
    station.name = "idf"
    sock = MagicMock()
    replies = []

    def send(packet):
        if int.from_bytes(packet[6:8], "big") != 0:
            replies.append(b"\0" + packet[1:])

    sock.send.side_effect = send
    sock.recv.side_effect = lambda _: replies.pop()
    with TemporaryDirectory() as folder, patch.object(linux_burst, "private_profile", return_value=()), \
            patch.object(linux_burst, "start_external") as start, patch.object(linux_burst, "lease"), \
            patch.object(linux_burst.socket, "socket") as open_socket, patch("time.sleep"), \
            patch("select.select", side_effect=lambda *_: (bool(replies), [], [])), redirect_stdout(StringIO()):
        path = Path(folder) / "timings.csv"
        open_socket.return_value.__enter__.return_value = sock
        try:
            linux_burst.run(station, None, 12, burst_size=3, timing_path=path)
            raise AssertionError("missing replies passed")
        except RuntimeError as error:
            assert "Missing traffic" in str(error)
        with path.open(newline="") as file:
            rows = list(csv.reader(file))
        assert rows[0] == ["trial", "sleep", "sequence", "position", "payload_bytes", "sent_us", "received_us"]
        assert len(rows) == 49
        for i, row in enumerate(rows[1:]):
            trial, seq = divmod(i, 12)
            assert row[:4] == [str(trial + 1), ("off", "max", "max", "off")[trial], str(seq), str(seq % 3)]
            if seq:
                assert int(row[6]) >= int(row[5]) >= 0
            else:
                assert row[4:] == ["1472", "0", ""]
        try:
            linux_burst.run(station, None, 12, timing_path=path)
            raise AssertionError("overwrote existing timing results")
        except FileExistsError:
            assert start.call_count == 1 and len(path.read_text().splitlines()) == 49
    print("PASS  HT20 timing CSV records each trial and lost replies without replacing earlier results")


check_timing_csv()


def check_wake_retry():
    for ap in (["--external-ap", "--idf", "port"], ["--wifi-device", "wlan0"]):
        with patch("sys.argv", ["linux_burst.py", "--wake-check"] + ap), redirect_stderr(StringIO()) as errors:
            try:
                linux_burst.main()
                raise AssertionError("wake check on an incompatible station")
            except SystemExit as error:
                assert error.code == 2 and "--wake-check requires" in errors.getvalue()
    for delay, retries, ok in ((0, 0, False), (9999, 1, False), (10_000, 1, True),
                               (12_000, 0, False), (15_000, None, True), (99_999, 1, True),
                               (100_000, 1, False), (1_000_000, None, False)):
        station = Mock()
        station.name = "cedar"
        station.measure.side_effect = [delay, 15_000]
        samples = burst_samples()
        if retries is not None:
            samples[2].update(wake_failed=0, tim_retries=0)
            samples[3].update(wake_failed=1, tim_retries=retries)
        with patch.object(linux_burst, "private_profile", return_value=()), \
                patch.object(linux_burst, "start_external"), patch.object(linux_burst, "lease"), \
                patch.object(linux_burst.socket, "socket"), patch.object(linux_burst, "echo", return_value=0), \
                patch.object(linux_burst, "burst_snapshot", side_effect=samples), patch("time.sleep"), \
                redirect_stdout(StringIO()) as output:
            try:
                linux_burst.run(station, None, 120, wake_check=True)
                assert ok
            except RuntimeError as error:
                assert not ok and "timely wake retry" in str(error)
        commands = [c.args[0] for c in station.command.call_args_list]
        assert commands == ["s", "C", "U", "M0", "M", "TWK", "M", "TWK", "M0", "U", "TK", "D", "Q"]
        assert [c.args for c in station.measure.call_args_list] == [(b"TWD", b"WAKE")] * 2
        assert [c.args for c in station.result.call_args_list] == [("TWD",)] * 2
        assert ("FAIL  Expected a buffered wake retry" in output.getvalue()) == (not ok)
    print("PASS  Buffered wake checks distinguish missing, slow and timely retries on both sleep trials")


check_wake_retry()


def check_spaced():
    station = Mock()
    station.name = "cedar"
    samples = burst_samples()
    for sample in samples:
        sample["rx_ampdu"] = sample["tx_ba_acked"] = 0
    with patch.object(linux_burst, "wireless_ap"), patch.object(linux_burst.socket, "socket"), \
            patch.object(linux_burst, "echo", return_value=0) as send, \
            patch.object(linux_burst, "burst_snapshot", side_effect=samples), \
            patch("time.sleep"), redirect_stdout(StringIO()):
        linux_burst.run(station, "wlan0", 120, spaced=True)
    assert send.call_count == 4
    assert all(c.args[1:] == (1, 10) and c.kwargs["interval"] == 1.15 for c in send.call_args_list)
    assert [c.kwargs["extra_wait"] for c in send.call_args_list] == [0, 1.024, 1.024, 0]
    for spaced, buffered, lost in ((True, 0, 0), (True, 1, 1), (False, 1, 0)):
        before, after = samples[2:4]
        after["buffered"] = buffered
        with patch.object(linux_burst, "echo", return_value=lost), \
                patch.object(linux_burst, "burst_snapshot", side_effect=[before, after]), \
                patch("time.sleep"), redirect_stdout(StringIO()):
            assert not linux_burst.trial(station, Mock(), 2, 10 if spaced else 120, False, spaced=spaced)
    print("PASS  Spaced HT20 checks require delivery and sleep evidence while keeping burst aggregation checks")


check_spaced()


def check_partial_delivery():
    from ht_echo import echo
    # Losing the last three packets of the first burst removes the only
    # examples of two sizes in a twelve-packet test.
    for strict in (True, False):
        sock = Mock()
        replies = []

        def send(packet):
            if int.from_bytes(packet[6:8], "big") not in (3, 4, 5):
                replies.append(b"\0" + packet[1:])

        sock.send.side_effect = send
        sock.recv.side_effect = lambda _: replies.pop(0)
        with patch("select.select", side_effect=lambda *_: (bool(replies), [], [])), redirect_stdout(StringIO()):
            try:
                lost = echo(sock, count=12, require_all_sizes=strict)
                assert not strict and lost == 3
            except RuntimeError as error:
                assert strict and "payload size" in str(error)
    for external, code, reason, count in ((False, 263, 0, 4), (True, 259, 0, 4),
                                          (True, 263, 200, 4), (True, 263, 0, 0)):
        board = Console([f"WIRE RESULT {code} {reason} 0 0 0 {count}"])
        try:
            linux_burst.gateway(WifiBoard(board, "idf"), external)
            raise AssertionError("continued after an invalid gateway result")
        except linux_burst.CommandFailure:
            assert board.received == b"U\n"
    def short_ping(op):
        if op == "U":
            raise linux_burst.CommandFailure("idf", op, 263, 0, 0, 0, 0, 4)

    station = Mock()
    station.name = "idf"
    station.command.side_effect = short_ping

    with patch.object(linux_burst, "private_profile", return_value=()), \
            patch.object(linux_burst, "start_external"), patch.object(linux_burst, "lease"), \
            patch.object(linux_burst.socket, "socket"), patch.object(linux_burst, "trial", return_value=True) as trial, \
            redirect_stdout(StringIO()) as output:
        try:
            linux_burst.run(station, None, 120)
            raise AssertionError("partial gateway delivery passed the comparison")
        except RuntimeError as error:
            assert "Missing traffic" in str(error)
    assert trial.call_count == 4 and output.getvalue().count("4/5 replies") == 2
    assert [c.args[0] for c in station.command.call_args_list][-3:] == ["TK", "D", "Q"]
    print("PASS  Partial delivery fails the run after preserving the other HT20 trials and shutdown checks")


check_partial_delivery()

for link in (BLE, CLASSIC):
    with patch("wifi_pair.time.sleep"):
        ap, station = Mock(), Mock()
        prefix = link.protocol.encode() + b" "
        good = [prefix + b"1 %d 0" % value for value in (90, 98, 107, 116, 125)]
        ap.wait.return_value = prefix + b"1 0 0"
        station.wait.side_effect = good
        assert link.continues(ap, station) == 125
        for bad in (b"1 98 0", b"1 107 1", b"0 107 0", b"107"):
            station.wait.side_effect = [*good[:2], prefix + bad, *good[3:]]
            try:
                link.continues(ap, station)
            except RuntimeError:
                pass
            else:
                raise AssertionError("invalid or stalled Bluetooth link accepted")
    print(f"PASS  Continued {link.activity} required after Wi-Fi stops")


for name, profile, suffix in (("cedar", "T", ""), ("idf", "p", "-idf")):
    station, ap, link = Mock(), Mock(), Mock()
    station.name = name
    events = []
    station.command.side_effect = lambda op, *args: events.append(op)
    link.start.side_effect = lambda *args: events.append("Classic") or 1
    link.continues.side_effect = lambda *args, seconds=4: events.append(seconds) or 100
    with redirect_stdout(StringIO()):
        coexist(ap, station, link, "classic-idle" + suffix)
    assert events == ["Classic", profile, "M0", "s", "C", 8, "TK", "U", "TK", "D", "Q", 4]
    assert [c.args[0] for c in ap.command.call_args_list] == ["A", "L", "E", "Q"]
print("PASS  Classic idle case leaves Wi-Fi quiet before checking lease and pings on both drivers")


def check_classic_roles():
    import wifi_pair

    for case in ("classic-first", "classic-burst-idf"):
        for requested in (None, "station", "ap"):
            station, ap = Mock(ready=False), Mock(ready=False)
            burst = "burst" in case
            order = (station, ap) if burst else (ap, station)
            with patch("wifi_pair.time.sleep"), patch("wifi_pair.coexist") as cycles, \
                    patch("wifi_pair.ht_bursts") as bursts, redirect_stdout(StringIO()):
                wifi_pair.run(station, ap, case, classic_client=requested)
            link = bursts.call_args.kwargs["link"] if burst else cycles.call_args.args[2]
            client = {"station": station, "ap": ap, None: order[1]}[requested]
            server = station if client is ap else ap
            server.wait.return_value = b"CLASSIC 1 19 0"
            client.wait.side_effect = [b"CLASSIC 1 17 0", b"CLASSIC 1 18 0"]
            assert link.start(*order) == 17 and link.progress(*order) == 18
            server.command.assert_called_once_with("@P", client.command.call_args.args[1])
            client.command.assert_called_once_with("@C", server.command.call_args.args[1])

    for flags in (["--case", "ble"], ["--case", "classic", "--classic-ssh", "laptop"]):
        with patch.dict("sys.modules", {"serial": Mock()}), redirect_stderr(StringIO()) as errors, \
                patch("sys.argv", ["wifi_pair.py", "--classic-client", "ap", *flags]):
            try:
                wifi_pair.main()
            except SystemExit as error:
                assert error.code == 2 and "--classic-client" in errors.getvalue()
            else:
                raise AssertionError("Invalid Classic initiator accepted")


check_classic_roles()
print("PASS  Paired Classic checks count the selected L2CAP client's echoes in both directions")


station, ap, peer = Mock(), Mock(), Mock()
peer.stdout.readline.side_effect = ["CONTROLLER 001122334455\n", "CONNECTED\n"]
peer.poll.return_value = None
station.wait.return_value = b"CLASSIC 1 1 0"
remote = LinuxClassic(station, peer)
with patch("select.select", return_value=([peer.stdout], [], [])), \
        patch("wifi_pair.secrets.token_hex", return_value="0123456789"):
    assert remote.start(ap, station) == 1
station.command.assert_called_once_with("@P", b"0123456789001122334455")
peer.stdin.write.assert_called_once_with("06:01:23:45:67:89\n")
assert not ap.mock_calls
station.wait.return_value = b"CLASSIC 1 13 0"
with redirect_stdout(StringIO()):
    remote.check_burst(station, None, 8)
    try:
        remote.check_burst(station, None, 9)
    except RuntimeError:
        pass
    else:
        raise AssertionError("too few concurrent L2CAP echoes accepted")
peer.poll.return_value = 1
try:
    remote.progress(station, ap)
except RuntimeError:
    pass
else:
    raise AssertionError("dead Linux peer accepted")
print("PASS  Linux Classic client keeps its address and leaves AP Bluetooth idle")

with patch("subprocess.Popen") as spawn, redirect_stdout(StringIO()) as log:
    peer = spawn.return_value.__enter__.return_value
    peer.returncode = 0
    peer.communicate.return_value = ("VERIFIED 123\n", None)
    try:
        with bluetooth_link("classic-burst", station, "peer"):
            raise RuntimeError("missing Wi-Fi replies")
    except RuntimeError as error:
        assert str(error) == "missing Wi-Fi replies"
    else:
        raise AssertionError("Wi-Fi failure hidden by successful Bluetooth traffic")
    assert "Linux verified 123 numbered echoes" in log.getvalue()
    peer.communicate.return_value = ("", None)
    try:
        with bluetooth_link("classic-burst", station, "peer"):
            pass
    except RuntimeError as error:
        assert "did not confirm" in str(error)
    else:
        raise AssertionError("missing Linux Bluetooth result accepted")
print("PASS  Linux echo totals survive a Wi-Fi failure and are required for a successful trial")


def check_classic_setup():
    target = "06:01:23:45:67:89"
    for errors in ([], [errno.EHOSTDOWN], [errno.EHOSTDOWN] * 2, [errno.ECONNREFUSED]):
        first, second = Mock(), Mock()
        for sock, code in zip((first, second), errors):
            sock.connect.side_effect = OSError(code, "test")
        log = StringIO()
        # Host tests also run on platforms without Bluetooth sockets.
        with patch("classic_linux.socket") as api, redirect_stderr(log), \
                patch("classic_linux.time.monotonic", side_effect=[0, 0, 5, 5]):
            api.socket.side_effect = [first, second]
            try:
                result = classic_connect(target)
            except OSError as error:
                assert len(errors) == 2 or errors == [errno.ECONNREFUSED]
                assert error.errno == errors[-1]
            else:
                assert not errors or errors == [errno.EHOSTDOWN]
                assert result is (second if errors else first)
                result.close.assert_not_called()
            retry = errors[:1] == [errno.EHOSTDOWN]
            assert api.socket.call_count == 1 + retry
            assert bool(log.getvalue()) == retry
            first.connect.assert_called_once_with((target, 0x1001))
            if errors:
                first.close.assert_called_once()
            if retry:
                second.settimeout.assert_called_once_with(8)
                second.connect.assert_called_once_with((target, 0x1001))
            if len(errors) == 2:
                second.close.assert_called_once()
    with patch("classic_linux.socket") as api, patch("classic_linux.time.monotonic", side_effect=[0, 0, 13]):
        api.socket.return_value.connect.side_effect = OSError(errno.EHOSTDOWN, "late")
        try:
            classic_connect(target)
        except OSError as error:
            assert error.errno == errno.EHOSTDOWN and api.socket.call_count == 1
        else:
            raise AssertionError("Classic exceeded its initial connection deadline")


check_classic_setup()
print("PASS  Classic retries only the first EHOSTDOWN within the original connect timeout")


def check_classic_teardown():
    target = "06:01:23:45:67:ab"
    controller = "Controller AB:00:11:22:33:44 Test\n"
    for case in ("good", "wrong", "late error", "stuck"):
        sock = MagicMock()
        sock.__enter__.return_value = sock
        sock.send.side_effect = len

        def echo(_):
            if case == "wrong" or (case == "late error" and sock.send.call_count == 2):
                return b"wrong"
            return sock.send.call_args[0][0]

        sock.recv.side_effect = echo
        devices = "Device 06:00:11:22:33:44 Other\n"
        if case == "stuck":
            devices += f"Device {target.upper()} Test\n"
        output = StringIO()
        ready = ([1], [], [])
        with patch("classic_linux.subprocess.check_output", side_effect=[controller, devices]), \
                patch("classic_linux.connect", return_value=sock), \
                patch("classic_linux.subprocess.run") as command, \
                patch("classic_linux.sys.stdin", StringIO(target + "\n")), \
                patch("classic_linux.select.select", side_effect=[ready, ([], [], []) if case == "late error" else ready]), \
                redirect_stdout(output):
            try:
                classic_client()
            except RuntimeError as error:
                assert case != "good" and "VERIFIED" not in output.getvalue()
                assert ("stayed connected" if case == "stuck" else "incorrect L2CAP echo") in str(error)
            else:
                assert case == "good" and output.getvalue().endswith("CONNECTED\nVERIFIED 1\n")
            sock.__exit__.assert_called_once()
            if case == "wrong":
                command.assert_not_called()
            else:
                command.assert_called_once()
                assert command.call_args[0][0] == ["bluetoothctl", "disconnect", target]


check_classic_teardown()
print("PASS  Linux releases only the verified Classic test link before board reset")


for direct in (False, True):
    ap, station = Mock(), Mock()
    output = StringIO()
    with redirect_stdout(output):
        scan_join(ap, station, direct)
    commands = ["CC"] if direct else ["FM", "C"]
    assert [c.args[0] for c in station.command.call_args_list] == ["S", *commands, "U", "D", "Q"]
    assert [c.args[0] for c in ap.command.call_args_list] == ["H", "L", "E", "Q"]
    fixture = ap.command.call_args_list[0].args[1]
    assert fixture == station.command.call_args_list[0].args[1] and fixture.decode() not in output.getvalue()
print("PASS  Paired hidden-AP checks distinguish multi-name discovery from a direct scan join")


def check_fast_retries():
    for name, auth, again in (("cedar", "cedarmac: Authentication attempt 1", "cedarmac: Authentication attempt 2"),
                              ("idf", "wifi:state: init -> auth (0xb0)", "wifi:state: auth -> assoc (0x0)")):
        for limit in range(3):
            reason = 202 if name == "idf" and limit == 1 else 204
            report = f"WIRE RETRY 0 {limit} {reason} 0 0 12500"
            result = f"WIRE RESULT 0 {reason} 0 0 0 0"
            events = [auth, again] * (limit + 1)
            port = Console([*events, report, result])
            text = WifiBoard(port, name).retry_trial(limit, "failure")
            assert port.received == f"RT{limit}\n".encode() and f"attempts {limit + 1}," in text
            for invalid in ([*events[1:], report], [*events, auth, report],
                            [*events, report.replace("RETRY 0", "RETRY 1")],
                            [*events, f"WIRE RETRY 0 {limit + 1} {reason} 0 0 100"],
                            [*events, f"WIRE RETRY 0 {limit} 201 0 0 100"],
                            [*events, f"WIRE RETRY 0 {limit} 200 1 0 100"],
                            [*events, "WIRE READY cedar"], [*events, "Guru Meditation"]):
                try:
                    WifiBoard(Console([*invalid, result]), name).retry_trial(limit, "failure")
                except RuntimeError:
                    pass
                else:
                    raise AssertionError("Invalid retry trace passed")
        success = [auth, "WIRE RETRY 0 2 0 1 1 300", "WIRE RESULT 0 0 0 0 0 0"]
        missing = ["WIRE RETRY 0 2 201 0 0 1400", "WIRE RESULT 0 201 0 0 0 0"]
        WifiBoard(Console(success), name).retry_trial(2, "success")
        WifiBoard(Console(missing), name).retry_trial(2, "missing")
        for scenario, trace in (("missing", [auth, *missing]),
                                ("success", [auth, "WIRE RETRY 0 2 200 1 0 6600", "WIRE RESULT 0 200 0 0 0 0"])):
            try:
                WifiBoard(Console(trace), name).retry_trial(2, scenario)
            except RuntimeError:
                pass
            else:
                raise AssertionError("Invalid control passed")

    ap, station = Mock(), Mock()
    ap.command.return_value = (1, 0, 0, 0)
    output = StringIO()
    fixtures = [bytes([char]) * 56 for char in b"12345678"]
    with redirect_stdout(output), patch("wifi_pair.profiles", side_effect=fixtures):
        fast_retries(ap, station)
    assert ap.boot.call_count == station.boot.call_count == 5
    assert [c.args for c in station.retry_trial.call_args_list] == [
        (2, "success"), (2, "missing"), (0, "failure"), (1, "failure"), (2, "failure")]
    assert [c.args[0] for c in station.command.call_args_list] == ["S", "U", "Q"] + ["S", "Q"] * 4
    assert [c.args[0] for c in ap.command.call_args_list] == ["A", "L", "P", "Q"] + ["A", "Q"] * 3
    aps = [c.args[1] for c in ap.command.call_args_list if c.args[0] == "A"]
    clients = [c.args[1] for c in station.command.call_args_list if c.args[0] == "S"]
    assert aps[0] == clients[0] and len({p[:8] for p in clients}) == 5
    for a, s in zip(aps[1:], clients[2:]):
        assert a[:8] == s[:8] and a[8:32] != s[8:32] and a[32:] != s[32:]
    assert all(p.decode() not in output.getvalue() for p in aps + clients)


check_fast_retries()
print("PASS  Paired fast-scan tests count new authentications, isolate each trial and require DHCP on success")


summary = ("cedarmac: PS status cycles 5, off 2980 ms of 5340 ms, buffered 1, local 2, "
           "missed 0, failed 0, DTIM 1, policy max, listen 8, longest 808553 us")
early = summary.replace("buffered 1", "buffered 0")
station = WifiBoard(Log([early, summary, early]), "cedar")
station.require_buffered_delivery()
with patch("wifi_pair.time.monotonic", side_effect=[0, 1, 13]):
    try:
        station.require_buffered_delivery()
    except RuntimeError as error:
        assert "this connection" in str(error)
    else:
        raise AssertionError("sleep evidence reused after reconnect")
for bad in (summary.replace("808553", "330000"), summary.replace("listen 8", "listen 3"),
            summary.replace("max", "min"), summary.replace("cycles 5", "cycles 0"),
            "WIRE READY cedar", "Guru Meditation"):
    with patch("wifi_pair.time.monotonic", side_effect=[0, 1, 13]):
        try:
            WifiBoard(Log([bad]), "cedar").require_buffered_delivery()
        except RuntimeError:
            pass
        else:
            raise AssertionError("invalid paired sleep report accepted")
print("PASS  Wi-Fi pair test waits for buffered delivery and a full nap on each association")


class VendorReport(Log):
    def write(self, data):
        assert data == b"W\n"

    def flush(self):
        pass


for expected in (0x0cc, 0x333, 0x044, 0x111):
    ok = f"WIRE VENDOR {expected}"
    WifiBoard(VendorReport([ok]), "cedar").vendor_report(expected)
    for invalid in ("WIRE VENDOR 0", "WIRE VENDOR bad", "WIRE READY idf",
                    f"WIRE VENDOR {expected | 2}", f"WIRE VENDOR {expected ^ 1}"):
        if invalid == ok:
            continue
        try:
            WifiBoard(VendorReport([invalid]), "cedar").vendor_report(expected)
        except RuntimeError:
            pass
        else:
            raise AssertionError("unexpected or stale vendor slot accepted")
print("PASS  Wi-Fi pair test checks both vendor slots and removal in each direction")


class RateReport(VendorReport):
    def write(self, data):
        assert data == b"I\n"


for peer, is_ap, disabled, expected in (("cedar", False, True, "10 10 0 10"),
                                       ("idf", True, True, "21 21 0 21"),
                                       ("cedar", True, False, "21 21 21 0"),
                                       ("idf", True, False, "21 21 5 16"),
                                       ("idf", False, False, "10 10 10 0")):
    report = f"WIRE RATES {expected}"
    WifiBoard(RateReport([report + " 0"]), "test").rate_report(peer, is_ap, disabled)
    for invalid in (report, report + " 1", "WIRE RATES 0 0 0 0 0", "WIRE RATES 21 21 21 21 0",
                    "WIRE RATES 10 0 10 0 0", "WIRE RESULT 0 0 0 0 0 0"):
        try:
            WifiBoard(RateReport([invalid]), "test").rate_report(peer, is_ap, disabled)
        except RuntimeError:
            pass
        else:
            raise AssertionError("incomplete or mixed rate report accepted")
print("PASS  Paired radio tests check advertised rates and actual management frame speeds")


def check_rate_setters():
    ok = "WIRE STATUS 0"
    for driver, start in (("cedar", (0, 11, 18, 27)), ("idf", (11, 18, 27, 0))):
        stopped = "WIRE STATUS 4294967295" if driver == "idf" else ok
        running = ok if driver == "idf" else "WIRE STATUS 12291"
        tx, rx = [], [ok]
        for i, (initial, live) in enumerate(zip(start, (18, 27, 0, 11))):
            frames = []
            for j, rate in enumerate((initial, initial, initial, live)):
                token = i * 4 + j + 1
                frames.append(f"WIRE FRAME {token} 232 {rate} 42 0 0")
                rx.append(f"WIRE FRAME {token} 256 {rate} 42 6 0")
            tx.extend((ok, stopped, ok, frames[0], running, frames[1], ok, ok, frames[2], ok, frames[3], ok))
        rx.append(ok)
        with redirect_stdout(StringIO()):
            check_radio_rates(Radio(Console(tx), driver), Radio(Console(rx), "peer"))
        # A wrong return, changed restart rate, missed ACK or stale peer
        # measurement must fail even if the other reports look correct.
        for target, index, bad in ((tx, 4, stopped), (tx, 8, "WIRE FRAME 3 232 27 42 0 0"),
                                   (tx, 10, "WIRE FRAME 4 232 18 42 0 1"),
                                   (tx, 10, "WIRE FRAME 4 232 18 42 0 2"),
                                   (rx, 4, "WIRE FRAME 4 256 18 42 1 0"),
                                   (rx, 4, f"WIRE FRAME 4 256 {start[0]} 42 6 0")):
            old, target[index] = target[index], bad
            try:
                check_radio_rates(Radio(Console(tx), driver), Radio(Console(rx), "peer"))
            except RuntimeError:
                pass
            else:
                raise AssertionError("inconsistent TX rate test accepted")
            target[index] = old


check_rate_setters()
print("PASS  Rate setter status, peer measurements, acknowledgments and restart behavior")


def check_confirmations():
    cedar, stock = Mock(ready=False), Mock(ready=False)
    cedar.name, stock.name = "cedar", "idf"
    output = StringIO()
    report = StringIO()
    for radio in (cedar, stock):
        radio.power.return_value = 78
        radio.measurement.return_value = (2500, 2, 1, -27, -92)

    def result(sender, receiver, token, kind, length, rate, stage, channel):
        assert channel == 11 and kind in (0, 2) and rate in (11, 18, 27)
        return token, int(sender is cedar and length == 32)

    with patch("radio_pair.pair"), patch("radio_pair.time.sleep"), redirect_stdout(output), \
            patch("radio_pair.frame_result", side_effect=result):
        try:
            run_radio(cedar, stock, "confirmations", 11, csv.writer(report))
        except RuntimeError as err:
            assert "24 peer-verified frames lacked TX confirmation" in str(err)
        else:
            raise AssertionError("unconfirmed transmissions were counted as successes")
    assert "cedar channel 11, peer received 144, confirmed 120" in output.getvalue()
    assert "idf channel 11, peer received 144, confirmed 144" in output.getvalue()
    rows = list(csv.DictReader(StringIO(report.getvalue())))
    assert len(rows) == 288 and sum(int(row["tx_failed"]) for row in rows) == 24
    assert rows[0]["sender"] == "cedar" and rows[-1]["sender"] == "idf"
    assert all(row["callback_us"] == "2500" and row["copies"] == "2" for row in rows)

    report = StringIO()
    cedar.name = "idf"
    for radio in (cedar, stock):
        radio.power.side_effect = lambda limit: limit
    with patch("radio_pair.pair"), patch("radio_pair.time.sleep"), redirect_stdout(output), \
            patch("radio_pair.frame_result", return_value=(17, 0)):
        run_radio(cedar, stock, "confirmations-idf", 1, csv.writer(report), (8, 32))
    rows = list(csv.DictReader(StringIO(report.getvalue())))
    assert Counter((r["sender"], r["sender_limit"], r["peer_limit"]) for r in rows) == {
        ("idf-first", "8", "32"): 144, ("idf-reference", "32", "8"): 144}


check_confirmations()
print("PASS  Short-frame check distinguishes receipt from TX confirmation in both directions")
print("PASS  Matched ESP-IDF control keeps direction and requested power tied to serial ports")


def check_copy_counts():
    def sample(done, rx):
        sender = Radio(Console(["WIRE DONE " + done]), "cedar")
        peer = Radio(Console(["WIRE RX " + rx]), "idf")
        return sender.measurement(peer, 17)

    good = "17 4 3 -27 -92"
    assert sample("17 943", good) == (943, 4, 3, -27, -92)
    for done, rx in (("16 12", good), ("17 12", "16 1 0 -28 -90"),
                     ("17 12", "17 0 0 -28 -90"), ("17 12", "17 2 3 -28 -90")):
        try:
            sample(done, rx)
        except RuntimeError:
            pass
        else:
            raise AssertionError("stale or inconsistent transmission report accepted")


check_copy_counts()
print("PASS  Callback timing and copy counts must describe the requested frame")


def check_history():
    first = "WIRE RECORD 6000000000 2 8 6 0 0 1 3 4" + " 0" * 13
    last = "WIRE RECORD 6000100000 2 4 6 0 8" + " 0" * 16
    lines = ["WIRE HISTORY 2 9 1 4", first, last, "WIRE RESULT 0 8 0 0 0 0"]
    rows, lost, frozen, mask = station_history(WifiBoard(Console(lines), "cedar"))
    assert (lost, frozen, mask) == (9, 1, 4)
    assert rows[0]["delivered"] == 4 and rows[1]["us"] == 6000100000
    for index, wrong in ((0, "WIRE HISTORY 2 0 0 4"), (0, "WIRE HISTORY 2 0 1 32"),
                         (1, last), (2, last.replace("6000100000", "100")), (2, last + " 0")):
        bad = lines.copy()
        bad[index] = wrong
        try:
            station_history(WifiBoard(Console(bad), "cedar"))
        except RuntimeError:
            continue
        raise AssertionError("Invalid station history accepted")


check_history()
print("PASS  Station history validates timestamps, trigger position and record length")


class SleepReply(Log):
    def write(self, data):
        assert data == b"T5\n"

    def flush(self):
        pass


ps = ("CedarMAC sleep policy 2 effective 2 locks 0 naps 6 buffered 2 missed 0 "
      "off_us 3160000 longest_us 810000")
result = "WIRE RESULT 0 0 0 0 0 0"
baseline = WifiBoard(Log([summary]), "cedar").require_buffered_delivery()
assert baseline == (5, 2980, 1, 808553)
WifiBoard(SleepReply([ps, result]), "cedar").check_sleep_stats(*baseline)
for bad in ([], [ps, ps], [ps.replace("locks 0", "locks 1")], [ps.replace("effective 2", "effective 0")],
            [ps.replace("3160000", "2979999")], [ps.replace("810000", "808552")],
            [ps.replace("naps 6", "naps 4")], [ps.replace("buffered 2", "buffered 0")],
            ["CedarMAC traffic sta_rx 2", ps]):
    try:
        WifiBoard(SleepReply([*bad, result]), "cedar").check_sleep_stats(*baseline)
    except RuntimeError:
        pass
    else:
        raise AssertionError("inconsistent statistics accepted")
print("PASS  Power-save statistics agree with this connection's sleep and buffered delivery report")


class RoamPort(Log):
    def __init__(self, initial=0, moved=0, gap="210000 38 40"):
        self.ops = []
        self.holds = {"C": initial, "5": moved}
        self.gap = gap

    def write(self, data):
        op = data[:1].decode()
        self.ops.append(op)
        final = f"WIRE GAP {self.gap}" if op == "-" else result
        delayed = ["cedarmac: Submitted deferred initial key reply"] * self.holds.get(op, 0)
        self.lines = iter([*delayed, final])

    def flush(self):
        pass


def radio_move(port, moves=1, busy=False):
    peer = RoamPort()
    with redirect_stdout(StringIO()):
        roam(WifiBoard(peer, "cedar"), WifiBoard(port, "cedar"), True, busy=busy, moves=moves)
    assert peer.ops.count("9") == port.ops.count("5") == port.ops.count("-") == moves
    assert port.ops.count("C") == port.ops.count("D") == port.ops.count("Q") == 1


radio_move(RoamPort(), moves=6)
radio_move(RoamPort(2, 2), busy=True)
for simulated in (RoamPort(1, 3), RoamPort(3, 1), RoamPort(2, 2, "0 39 40"),
                  RoamPort(2, 2, "210000 3 40"), RoamPort(2, 2, "210000 38 39")):
    try:
        radio_move(simulated, busy=True)
    except RuntimeError:
        pass
    else:
        raise AssertionError("incomplete reply deferrals or invalid probe counts accepted")
print("PASS  Repeated roaming uses one connection and verifies deferred replies separately on each join")
