#!/usr/bin/env python3
"""Compare heap and downlink traffic on a pair of original ESP32 boards."""
import argparse
import json
import re
import secrets
import statistics
import sys
import time


def read(port, pattern, timeout=15):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        line = port.readline().strip()
        if any(fault in line for fault in (b"abort()", b"Guru Meditation", b"assert failed",
                                            b"watchdog got triggered", b"CORRUPT HEAP", b"Rebooting...")):
            raise RuntimeError(f"Firmware fault on {port.name}")
        if not line.startswith(b"FOOT "):
            continue
        line = line[5:].decode("ascii", errors="replace")
        if failure := re.fullmatch(r"ERROR (\d+)", line):
            raise RuntimeError(f"Check failed on {port.name} at footprint.c line {failure[1]}")
        match = re.fullmatch(pattern, line)
        if not match:
            raise RuntimeError(f"Unexpected response on {port.name} while waiting for {pattern.split()[0]}")
        return match.groups()
    raise RuntimeError(f"Timeout on {port.name} waiting for {pattern.split()[0]}")


def reset(*ports):
    for port in ports:
        port.dtr = False
        port.rts = True
    time.sleep(0.16)
    for port in ports:
        port.reset_input_buffer()
        port.rts = False


def snapshot(port, stage):
    free, low, largest = map(int, read(port, fr"HEAP {stage} (\d+) (\d+) (\d+)"))
    if not 0 < low <= free or not 0 < largest <= free:
        raise RuntimeError("Inconsistent internal heap counters")
    return dict(free=free, minimum=low, largest=largest)


def trial(sta, ap):
    reset(sta, ap)
    channel, = read(ap, r"READY ap ([1-9]|10|11)")
    driver, = read(sta, rf"READY (stock|full|station (?:[4-9]|10)) {channel}")
    result = dict(driver=driver, channel=int(channel), before=snapshot(sta, "before"))
    # Each boot uses a new test network. No credentials on disk or in the result.
    profile = secrets.token_hex(20).encode() + b"\n"
    if ap.write(profile) != len(profile):
        raise RuntimeError("Short write to AP")
    read(ap, "LISTEN")
    if sta.write(profile) != len(profile):
        raise RuntimeError("Short write to station")
    result["started"] = snapshot(sta, "started")
    result["rssi"] = int(read(sta, r"LINK (-?\d+)", 25)[0])
    result["joined"] = snapshot(sta, "joined")
    for rate in (8, 16):
        received, duplicates = map(int, read(sta, fr"UDP {rate} (\d+) (\d+)"))
        sent, us = map(int, read(ap, fr"OFFER {rate} (\d+) (\d+)"))
        attempts = 3000000 * rate // (1200 * 8)
        if not 0 < received <= sent <= attempts or not 3000000 <= us < 10000000:
            raise RuntimeError("Inconsistent UDP counts or timing")
        result[f"udp{rate}"] = dict(attempts=attempts, sent=sent, received=received, duplicates=duplicates,
                                    us=us, offered_mbps=sent * 1200 * 8 / us,
                                    loss_pct=100 * (sent - received) / sent)
    received, us = map(int, read(sta, r"TCP (\d+) (\d+)"))
    sent = int(read(ap, r"STREAM (\d+)")[0])
    if not received or received != sent or not 3900000 <= us < 15000000:
        raise RuntimeError("Incomplete TCP stream or invalid timing")
    result["tcp"] = dict(received=received, us=us, mbps=received * 8 / us)
    result["traffic"] = snapshot(sta, "traffic")
    read(sta, r"LINK (-?\d+)", 25)
    result["rejoined"] = snapshot(sta, "joined")
    read(sta, "PASS")
    read(ap, "PASS")
    return result


def summary(runs):
    if len({(r["driver"], r["channel"]) for r in runs}) != 1:
        raise RuntimeError("The station firmware changed between runs")

    def median(stage, key):
        return statistics.median(r[stage][key] for r in runs)

    print(f"{runs[0]['driver']}, {len(runs)} verified runs")
    print(f"Median free after DHCP {median('joined', 'free'):g} B, largest block "
          f"{median('joined', 'largest'):g} B, minimum through traffic {median('traffic', 'minimum'):g} B")
    for key in ("udp8", "udp16"):
        sent = sum(r[key]["sent"] for r in runs)
        missing = sent - sum(r[key]["received"] for r in runs)
        rejected = sum(r[key]["attempts"] for r in runs) - sent
        print(f"UDP median offered {median(key, 'offered_mbps'):.2f} Mbit/s, "
              f"lost {missing}/{sent} ({100 * missing / sent:.2f}%), {rejected} sender rejections")
    rates = [r["tcp"]["mbps"] for r in runs]
    print(f"TCP median {median('tcp', 'mbps'):.2f} Mbit/s, range {min(rates):.2f}–{max(rates):.2f}")


def main():
    import serial

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--station", default="/dev/ttyUSB0")
    parser.add_argument("--ap", default="/dev/ttyUSB1")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--json", action="store_true", help="one JSON object per verified run")
    args = parser.parse_args()
    if args.station == args.ap or args.runs < 1:
        parser.error("choose distinct ports and a positive run count")
    runs = []
    options = dict(baudrate=115200, timeout=0.25, write_timeout=2, exclusive=True)
    try:
        with serial.Serial(args.station, **options) as sta, serial.Serial(args.ap, **options) as ap:
            try:
                for _ in range(args.runs):
                    result = trial(sta, ap)
                    runs.append(result)
                    if args.json:
                        print(json.dumps(result), flush=True)
                    else:
                        print(f"PASS  {result['driver']} WPA2, DHCP, UDP, TCP and reconnect", flush=True)
            finally:
                reset(sta, ap)
        if not args.json:
            summary(runs)
    except (RuntimeError, serial.SerialException) as exc:
        sys.exit(str(exc))


if __name__ == "__main__":
    main()
