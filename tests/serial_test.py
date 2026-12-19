#!/usr/bin/env python3
"""Reset a flashed ESP32 over RTS, display its log and check the requested milestone."""

import argparse
import ipaddress
import re
import socket
import sys
import time


PROBE_COUNT = 10
MIN_PROBE_GAP = 1.15


def probe_sleep(address, gap=MIN_PROBE_GAP):
    from ht_echo import echo

    target = ipaddress.IPv4Address(address)
    if target.is_unspecified or target.is_multicast or target.is_loopback:
        raise RuntimeError("Expected a unicast DHCP address")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_ICMP) as sock:
        sock.connect((str(target), 0))
        lost = echo(sock, burst_size=1, count=PROBE_COUNT, interval=gap)
        if lost:
            raise RuntimeError(f"Missing {lost} replies during modem sleep")


def sleep_timing(line, beacon_us, policy, interval):
    """Space probes beyond a full nap and optionally verify its duration."""
    report = re.search(r'DTIM (\d+), policy (\w+), listen (\d+), longest (\d+) us', line)
    strict = policy is not None or interval is not None
    if not report or not beacon_us:
        if strict:
            raise RuntimeError('missing modem sleep timing information')
        return MIN_PROBE_GAP, True  # Older DTIM-only firmware.
    dtim, actual, listen, longest = report.groups()
    dtim, listen, longest = int(dtim), int(listen), int(longest)
    if policy is not None and policy != actual:
        raise RuntimeError(f'expected sleep policy {policy}, got {actual}')
    if interval is not None and interval != listen:
        raise RuntimeError(f'expected listen interval {interval}, got {listen}')
    if not dtim or actual not in ('min', 'max'):
        return MIN_PROBE_GAP, False
    if actual == 'max':
        periods = min(listen, 5_000_000 // beacon_us)
    else:
        periods = min(listen, dtim, 512_000 // beacon_us)
    target = periods * beacon_us
    # Allow an early wake guard and scheduler jitter. Require at least
    # one nearly complete nap so a DTIM-only scheduler cannot pass as max.
    tolerance = max(15_000, beacon_us // 2)
    if strict and longest > target + tolerance:
        raise RuntimeError(f'longest nap {longest} us exceeds expected interval {target} us')
    gap = max(MIN_PROBE_GAP, target / 1_000_000 + 0.12)
    return gap, not strict or (target > 0 and longest >= target - tolerance)


def check_scan_wait(line, expected_ms):
    report = re.search(r'Scan wait, backoff (\d+) ms, elapsed (\d+) us, PHY off (\d+) us', line)
    if not report:
        raise RuntimeError('invalid scan wait report')
    delay, elapsed, off = map(int, report.groups())
    target = expected_ms * 1000
    # Allow a tick, MAC quiescence and PHY transitions. A delay with
    # continuous reception must fail even if the retry cadence is right.
    if delay != expected_ms or not target - 50_000 <= off <= elapsed <= target + 50_000:
        raise RuntimeError(f'expected a {expected_ms} ms scan wait with the PHY disabled')


def light_sleep_counts(line):
    """Only the SDK success counter proves the CPU actually slept."""
    match = re.fullmatch(r'light_sleep_counts:(\d+)\s+light_sleep_reject_counts:(\d+)', line.strip())
    return tuple(map(int, match.groups())) if match else None


class DfsCheck:
    """Compare complete ESP-IDF profiler snapshots from the current lease."""

    def __init__(self):
        self.first = self.latest = None
        self.rows = {}
        self.count = None

    def feed(self, line):
        if line.strip() == 'Lock stats:':
            self.rows.clear()
            self.count = None
        lock = re.match(r'cedarmac\s+APB_FREQ_MAX\s+0\s+(\d+)\s+(\d+)\s+', line)
        if lock:
            if int(lock[1]) > 1 or self.count is not None:
                raise RuntimeError('duplicate radio APB lock')
            self.count = int(lock[2])
        mode = re.match(r'(APB_MIN|APB_MAX|CPU_MAX)\s+(\d+)\s*M\s+(\d+)\s+', line)
        if not mode:
            return
        self.rows[mode[1]] = (int(mode[2]), int(mode[3]))
        if mode[1] != 'CPU_MAX':
            return
        if len(self.rows) != 3 or self.count is None:
            raise RuntimeError('incomplete DFS profile or missing radio APB lock')
        rows = [self.rows[key] for key in ('APB_MIN', 'APB_MAX', 'CPU_MAX')]
        low, radio, high = (row[0] for row in rows)
        if not 0 < low < 80 <= radio <= high:
            raise RuntimeError('expected a lower idle CPU frequency with DFS enabled')
        current = ([low, radio, high], [row[1] for row in rows], self.count)
        if self.latest:
            clocks, times, count = self.latest
            if (clocks != current[0] or self.count < count or
                    any(row[1] < old for row, old in zip(rows, times))):
                raise RuntimeError('DFS clocks changed or counters reset during the test')
        self.latest = current
        if not self.first:
            self.first = current

    def verify(self):
        if not self.first or self.first == self.latest:
            raise RuntimeError('need two DFS reports, enable CONFIG_CEDARMAC_DFS_REPORT')
        clocks, times, count = self.latest
        delta = [new - old for new, old in zip(times, self.first[1])]
        if count <= self.first[2] or min(delta) <= 0:
            raise RuntimeError('no fresh idle, radio, CPU or APB lock activity during DFS check')
        print('DFS mode times', ', '.join(f'{freq} MHz for {us / 1e6:.3f} s'
                                          for freq, us in zip(clocks, delta)))


def monitor(port, expect, timeout, security=None, sleep_policy=None, listen_interval=None,
            require_probe=False, require_scan_sleep=False, require_dfs=False, require_light_sleep=False):
    port.reset_input_buffer()
    port.rts = True
    time.sleep(0.12)
    port.rts = False

    end = time.monotonic() + timeout
    last = 'waiting for firmware startup'
    started = False
    installed = None
    probe_join = False
    associated = leased = False
    ht = tx = rx = False
    before = after = None
    beacon_us = None
    address = None
    scan_waits = 0
    checking_scans = expect == 'scan-sleep' or require_scan_sleep
    dfs = None
    first_sleep = last_sleep = None
    while time.monotonic() < end:
        line = port.readline().decode('utf-8', errors='replace').rstrip()
        if not line:
            continue
        print(line, flush=True)
        if any(marker in line for marker in (
            'Guru Meditation', 'abort() was called', 'assert failed', 'Brownout',
            'ESP_ERROR_CHECK failed', 'Task watchdog got triggered', 'Rebooting...', 'DMA error flags',
        )):
            raise RuntimeError(f'board reported a fault while {last}')
        if 'cedarmac: ESP32 station ' in line:
            if started:
                raise RuntimeError('unexpected restart')
            started = True
            last = 'waiting for beacons'
        if not started:
            continue
        if before and ('resuming scan' in line or 'cedarmac: Found ' in line):
            raise RuntimeError('station rejoined during the sleep check')
        if dfs and leased:
            dfs.feed(line)
        if require_light_sleep and leased and before:
            counts = light_sleep_counts(line)
            if counts:
                if last_sleep and any(a < b for a, b in zip(counts, last_sleep)):
                    raise RuntimeError('CPU sleep counters reset during the test')
                if first_sleep is None:
                    first_sleep = counts
                last_sleep = counts
        found = 'cedarmac: Found ' in line
        if checking_scans:
            if 'cedarmac: Scan wait' in line:
                check_scan_wait(line, 1000 << min(scan_waits, 3))
                scan_waits += 1
                if expect == 'scan-sleep' and scan_waits == 5:
                    return
                last = 'waiting for the next scan or discovery'
                continue
            if found:
                if expect == 'scan-sleep' or scan_waits < 2:
                    raise RuntimeError('network found before the required scan waits')
                checking_scans = False
            elif 'keys installed' in line or 'cedarmac: Associated' in line:
                raise RuntimeError('missing discovery after scan waits')
        if (re.search(r'cedarmac: (?:Listening|Found) .*beacons [1-9]', line)
                or 'cedarmac: First beacon after probe response' in line
                or (found and 'via probe response' not in line)):
            if expect == 'beacons':
                return
            last = 'receiving beacons, waiting for the configured network'
        if found:
            probe_join = bool(re.search(
                r'on channel (?:[1-9]|1[01]) via probe response, probes [1-9]\d*,', line))
            installed = None
            beacon_us = None
            associated = leased = False
            ht = tx = rx = False
            last = 'waiting for association'
        elif 'cedarmac: Ignoring protected AP' in line:
            last = 'waiting for an open AP with this SSID'
        elif 'cedarmac: Ignoring incompatible AP' in line:
            last = 'waiting for an AP with compatible security and rates'
        elif ' handshake, pairwise ' in line:
            last = 'waiting for key negotiation'
        elif 'cedarmac: Key negotiation failed' in line:
            last = 'retrying after a failed handshake'
            installed = None
            probe_join = False
        elif match := re.search(r'cedarmac: (WPA2?) keys installed', line):
            if require_probe and not probe_join:
                raise RuntimeError('expected discovery by a probe response before installing keys')
            installed = match.group(1).lower()
            if security and installed != security:
                raise RuntimeError(f'expected {security}, got {installed}')
            if expect == 'keys':
                return
            last = 'waiting for a DHCP lease'
        elif 'cedarmac: Associated, requesting DHCP' in line:
            if require_probe and not probe_join:
                raise RuntimeError('expected discovery by a probe response before association')
            if security and (installed or 'open') != security:
                raise RuntimeError(f'expected {security}, got {installed or "open"}')
            if expect == 'keys':
                raise RuntimeError('association did not install WPA keys')
            associated = True
            last = 'waiting for a DHCP lease'
        elif associated and 'cedarmac: Modem sleep ' in line:
            if match := re.search(r'beacon interval (\d+) TU', line):
                beacon_us = int(match.group(1)) * 1024
        elif associated and re.search(r'cedarmac: HT(20|40) negotiated,', line):
            ht = True
        elif ht and 'cedarmac: HT TX acknowledged MCS' in line:
            tx = True
        elif ht and 'cedarmac: HT RX delivered MCS' in line:
            rx = True
        elif 'resuming scan' in line and 'cedarmac:' in line:
            installed = None
            probe_join = False
            associated = leased = False
            ht = tx = rx = False
            last = 'waiting for the next association attempt'
        elif 'wifi-test: DHCP address ' in line:
            if not associated:
                raise RuntimeError('missing association before DHCP')
            if require_dfs and not leased:
                dfs = DfsCheck()
            leased = True
            if expect == 'dhcp':
                return
            address = line.split('DHCP address ', 1)[1].split(',', 1)[0]
            last = {'ht': 'waiting for bidirectional HT data',
                    'sleep': 'waiting for modem sleep after DHCP'}.get(expect, 'waiting for ping replies')
        elif expect == 'sleep' and leased and 'cedarmac: PS status' in line:
            m = re.search(r'cycles (\d+), off (\d+) ms of (\d+) ms, buffered (\d+)', line)
            if not m:
                raise RuntimeError('invalid modem sleep report')
            cycles, off, elapsed, buffered = map(int, m.groups())
            if off > elapsed or (off and not cycles):
                raise RuntimeError('inconsistent modem sleep counters')
            gap, full_nap = sleep_timing(line, beacon_us, sleep_policy, listen_interval)
            if not before and cycles >= 2 and off:
                before = (elapsed + round(PROBE_COUNT * gap * 1000) + 1500, buffered)
                probe_sleep(address, gap)
                last = 'waiting for a buffered wake and a return to sleep'
            elif before and elapsed >= before[0] and buffered > before[1]:
                # Exclude snapshots queued while sending the spaced probes.
                if after and cycles > after[0] and off > after[1]:
                    if full_nap:
                        if dfs:
                            dfs.verify()
                        if require_light_sleep:
                            if not first_sleep or last_sleep[0] <= first_sleep[0]:
                                raise RuntimeError('no new CPU light sleep entries, check CONFIG_CEDARMAC_DFS_REPORT')
                            print(f'CPU light sleep entries {last_sleep[0] - first_sleep[0]}, '
                                  f'rejected {last_sleep[1] - first_sleep[1]}')
                        return
                    last = 'waiting for a full nap at the selected interval'
                after = (cycles, off)
        elif expect == 'ping' and 'wifi-test: Gateway ping received ' in line:
            if not leased or expect != 'ping':
                raise RuntimeError(f'unexpected ping result while {last}')
            if re.search(r'received [1-3] of 3 replies', line):
                return
            raise RuntimeError('DHCP succeeded but the gateway did not answer ICMP')
        elif expect == 'ping' and ('wifi-test: DHCP supplied no gateway' in line or
                                   'wifi-test: Gateway ping failed' in line):
            raise RuntimeError('DHCP succeeded but the ping test could not run')
        if expect == 'ht' and leased and ht and tx and rx:
            return
    raise RuntimeError(f'timed out while {last}')


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('-p', '--port', default='/dev/ttyUSB0')
    parser.add_argument('--expect', choices=('beacons', 'keys', 'dhcp', 'ping', 'ht', 'sleep', 'scan-sleep'),
                        default='ping', help='sleep sends 10 ICMP probes after DHCP, '
                        'scan-sleep checks five PHY-off waits with the AP absent')
    parser.add_argument('--security', choices=('open', 'wpa', 'wpa2'),
                        help='require this security mode at association')
    parser.add_argument('--require-probe', action='store_true',
                        help='require the connection to start from a probe response')
    parser.add_argument('--require-scan-sleep', action='store_true',
                        help='require at least two PHY-off waits before first discovery')
    parser.add_argument('--require-dfs', action='store_true',
                        help='verify CPU mode times and radio lock activity with --expect sleep')
    parser.add_argument('--require-light-sleep', action='store_true',
                        help='require successful CPU sleeps during the buffered traffic check')
    parser.add_argument('--sleep-policy', choices=('min', 'max'),
                        help='check the reported policy and longest nap with --expect sleep')
    parser.add_argument('--listen-interval', type=int,
                        help='require this many beacon periods with --expect sleep')
    parser.add_argument('--timeout', type=float, help='seconds, default 110 for sleep checks and 45 otherwise')
    options = parser.parse_args()
    if options.timeout is None:
        options.timeout = 110 if options.expect in ('sleep', 'scan-sleep') or options.require_scan_sleep else 45
    if options.expect != 'sleep' and (
            options.require_dfs or options.require_light_sleep or options.sleep_policy or
            options.listen_interval is not None):
        parser.error('sleep options require --expect sleep')
    if options.listen_interval is not None and not 1 <= options.listen_interval <= 65535:
        parser.error('listen interval must be 1 through 65535')
    if options.timeout <= 0:
        parser.error('timeout must be positive')
    if options.expect in ('beacons', 'scan-sleep') and (
            options.security or options.require_probe or options.require_scan_sleep):
        parser.error('security, probe and scan recovery checks require a connection')
    if options.security == 'open' and options.expect == 'keys':
        parser.error('open networks have no WPA keys')
    try:
        with serial.Serial(options.port, 115200, timeout=0.5, exclusive=True) as port:
            port.dtr = False
            monitor(port, options.expect, options.timeout, options.security,
                    options.sleep_policy, options.listen_interval, options.require_probe,
                    options.require_scan_sleep, options.require_dfs, options.require_light_sleep)
    except (RuntimeError, OSError, ValueError) as error:
        sys.exit(f'FAIL  {error}')
    print(f'PASS  CedarMAC {options.expect}')


if __name__ == '__main__':
    main()
