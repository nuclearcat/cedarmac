#!/usr/bin/env python3
"""Reset a CedarMAC station, run laptop-to-board iPerf 2 tests, and read receiver results."""
import argparse
import csv
import ipaddress
import json
import math
import re
from statistics import median
import subprocess
import sys
import time


def radio_event(radio, line):
    """Keep the latest radio evidence for this association, without addresses."""
    if "cedarmac: Found " in line:
        radio.clear()
    elif match := re.search(r"Modem sleep (off|min|max), beacon interval (\d+) TU, listen interval (\d+)", line):
        radio.update(sleep_policy=match[1], beacon_tu=int(match[2]), listen_interval=int(match[3]))
    elif match := re.search(r"data rate ([\d.]+) Mbps, TX (\d+), retries (\d+), unconfirmed (\d+)", line):
        radio.update(rate_mbps=float(match[1]), tx_frames=int(match[2]), tx_retries=int(match[3]),
                     tx_unconfirmed=int(match[4]))
        if drops := re.search(r"handoff drops (\d+)(?:, waits (\d+))?", line):
            radio["tx_drops"] = int(drops[1])
            if drops[2]:
                radio["tx_waits"] = int(drops[2])
        if key := re.search(r"key retries (\d+)", line):
            radio["tx_key_retries"] = int(key[1])
    elif match := re.search(r"HT(20|40) negotiated, AP MCS mask (0x[0-9a-f]+)", line):
        radio.update(bandwidth_mhz=int(match[1]), ap_mcs_mask=int(match[2], 16))
    elif match := re.search(r"HT TX acknowledged MCS(\d+)(?:, (20|40) MHz, (short|long) GI)?", line):
        radio["first_tx_mcs"] = int(match[1])
        if match[2]:
            radio.update(first_tx_mhz=int(match[2]), first_tx_gi=match[3])
    elif match := re.search(r"HT RX delivered MCS(\d+), (\d+) MHz, (\w+) GI", line):
        radio.update(first_rx_mcs=int(match[1]), first_rx_mhz=int(match[2]), first_rx_gi=match[3])
    elif match := re.search(r"RX Block ACK TID (\d+), window (\d+)", line):
        radio.update(ba_tid=int(match[1]), ba_window=int(match[2]))
    elif match := re.search(r"TX Block ACK TID 0, window (\d+), spacing code (\d+)", line):
        radio.update(tx_ba_window=int(match[1]), tx_spacing_code=int(match[2]))
    elif match := re.search(r"TX A-MPDU Block ACK received for ([1-8]) of ([2-8]) members", line):
        if int(match[1]) <= int(match[2]):
            radio["tx_ampdu"] = True
    elif match := re.search(r"TX A-MPDU bursts (\d+), members (\d+), acknowledged (\d+), "
                            r"partial (\d+), missed (\d+)", line):
        radio.update(tx_bursts=int(match[1]), tx_members=int(match[2]), tx_members_acked=int(match[3]),
                     tx_bursts_partial=int(match[4]), tx_bursts_missed=int(match[5]))
    elif match := re.search(r"TX A-MPDU pairs (\d+), members acknowledged (\d+), partial (\d+), missed (\d+)", line):
        # Accept output from firmware that only sent pairs.
        radio.update(tx_bursts=int(match[1]), tx_members=2 * int(match[1]),
                     tx_bursts_partial=int(match[3]), tx_bursts_missed=int(match[4]),
                     tx_pairs=int(match[1]), tx_members_acked=int(match[2]),
                     tx_pairs_partial=int(match[3]), tx_pairs_missed=int(match[4]))
    elif "RX A-MPDU member delivered" in line:
        radio["rx_ampdu"] = True
    elif match := re.search(r"HT TX ACK (\d+), missed (\d+), HT RX data (\d+), RX MCS mask (0x[0-9a-f]+)", line):
        radio.update(ht_acked=int(match[1]), ht_missed=int(match[2]), ht_rx=int(match[3]),
                     rx_mcs_mask=int(match[4], 16))
        if tx := re.search(r"TX MCS mask (0x[0-9a-f]+)", line):
            radio["tx_mcs_mask"] = int(tx[1], 16)
    elif match := re.search(r"RX A-MPDU members (\d+), A-MSDUs (\d+), BA window (\d+)", line):
        radio.update(ampdu_members=int(match[1]), amsdus=int(match[2]), ba_window=int(match[3]))
        for field, label in (("delayed", "delayed"), ("skipped", "skipped"), ("no_memory", "no memory"),
                             ("rx_invalid", "invalid"), ("netif_drops", "netif drops")):
            if value := re.search(rf"{label} (\d+)", line):
                radio[field] = int(value[1])


def require_mode(radio, mode, width=None):
    if (mode or width) and not all(key in radio for key in ("bandwidth_mhz", "first_tx_mcs", "first_rx_mcs")):
        raise RuntimeError("No bidirectional HT traffic confirmed on this association")
    if width and radio.get("bandwidth_mhz") != width:
        raise RuntimeError(f"Requested HT{width}, negotiated HT{radio['bandwidth_mhz']}")
    if mode in ("ampdu", "both-ampdu") and not radio.get("rx_ampdu"):
        raise RuntimeError("No A-MPDU member delivered on this association")
    if mode == "both-ampdu" and not radio.get("tx_ampdu"):
        raise RuntimeError("No outgoing A-MPDU member acknowledged on this association")


def radio_summary(radio):
    if "bandwidth_mhz" not in radio:
        return "No HT negotiation reported"
    details = [f"HT{radio['bandwidth_mhz']} negotiated"]
    for direction in ("tx", "rx"):
        field = "first_" + direction
        if field + "_mcs" not in radio:
            continue
        record = f"first HT {direction.upper()} MCS{radio[field + '_mcs']}"
        if field + "_mhz" in radio:
            record += f" at {radio[field + '_mhz']} MHz with {radio[field + '_gi']} GI"
        details.append(record)
    if radio.get("rx_ampdu"):
        details.append("RX A-MPDU delivered")
    if radio.get("tx_ampdu"):
        details.append("TX A-MPDU acknowledged")
    return ", ".join(details)


def board_lines(port, timeout, radio=None, joining=False):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        line = port.readline().decode("utf-8", errors="replace").strip()
        if not line:
            continue
        if any(marker in line for marker in (
            "BENCH ERROR", "BENCH CLOSED", "Guru Meditation", "abort() was called",
            "assert failed", "Brownout", "ESP_ERROR_CHECK failed", "Task watchdog got triggered",
            "Rebooting...", "DMA error flags",
        )) or ("Link lost" in line and not joining):
            raise RuntimeError(f"Board reported {line}")
        if radio is not None:
            radio_event(radio, line)
        yield line


def ready(port):
    port.reset_input_buffer()
    port.rts = True
    time.sleep(0.12)
    port.rts = False
    station = address = None
    security = "open"
    channel = None
    radio = {}
    for line in board_lines(port, 50, radio, joining=True):
        if "cedarmac: ESP32 station " in line:
            if station:
                raise RuntimeError("Board restarted during setup")
            station = line.split()[-1]
        if match := re.search(r"cedarmac: Found .* on channel (\d+)", line):
            channel = int(match[1])
            security = "open"
            address = None
        if "resuming scan" in line and "cedarmac:" in line:
            # Only setup can retry. Losing the connection once the receiver
            # opens invalidates the benchmark and still raises an error.
            address = None
            radio.clear()
        if match := re.search(r"cedarmac: (WPA2?) keys installed", line):
            security = match[1]
        if match := re.search(r"wifi-test: DHCP address ([\d.]+),", line):
            address = ipaddress.IPv4Address(match[1])
        if match := re.search(r"BENCH READY ip=([\d.]+) port=(\d+) seconds=(\d+)", line):
            if not station or not address or str(address) != match[1]:
                raise RuntimeError("Receiver address did not match the station's DHCP log")
            target = {"ip": str(address), "port": int(match[2]), "window": int(match[3]),
                      "security": security, "channel": channel, "radio": radio}
            # Keep startup gateway pings outside the measured interval.
            for msg in board_lines(port, 4.5, radio):
                if "wifi-test: Gateway ping" in msg or "DHCP supplied no gateway" in msg:
                    break
            return target
        if address and "wifi-test: Gateway ping" in line:
            break
    if address:
        raise RuntimeError("No benchmark receiver. Enable CEDARMAC_BENCHMARK, build and flash.")
    raise RuntimeError("No DHCP address. Check serial port, SSID and security settings.")


def iperf(target, seconds, rate, size):
    cmd = ["iperf", "-c", target["ip"], "-p", str(target["port"]), "-t", str(seconds), "-y", "C"]
    if rate is None:
        # Bound the sender queue to keep the drain time small at low rates.
        cmd += ["-l", "8192", "-w", "32K"]
    else:
        cmd += ["-u", "-b", str(round(rate * 1_000_000)), "-l", str(size)]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, timeout=seconds + 12)
    # Use the sender's source port to match the board's report to this run.
    # 2.2.1 may also print a server row with the source and target reversed.
    if not proc.returncode:
        for row in csv.reader(proc.stdout.splitlines()):
            if len(row) >= 9 and row[3:5] == [target["ip"], str(target["port"])]:
                return int(row[2]), int(row[7])
    raise RuntimeError(f"iPerf did not report a completed send. {proc.stdout.strip()}")


def udp_counts(row, size):
    # iPerf 2.2 increments the sequence on a FIN retry without including
    # the retry in its byte report. Count the logical final packet once.
    total, remainder = divmod(row["sent_bytes"], size)
    received, trailing = divmod(row["bytes"], size)
    if (remainder or trailing or not 0 < received <= total <= row["total"] or
            received != row["total"] - row["lost"]):
        raise RuntimeError("UDP byte and sequence counts disagree. Check iPerf version and packet size.")
    row["fin_retries"] = row["total"] - total
    row["total"] = total
    row["lost"] = total - received
    row["loss_pct"] = 100 * row["lost"] / total


def result(port, protocol, source, sent, rate, size, radio=None):
    for line in board_lines(port, 5, radio):
        if "cedarmac: ESP32 station " in line:
            raise RuntimeError("Board restarted during the benchmark")
        if f"BENCH {protocol} " not in line:
            continue
        fields = {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", line)}
        if fields.get("port") != source:
            continue
        if fields.get("usec", 0) <= 0 or not fields.get("bytes"):
            raise RuntimeError(f"Invalid measurement. {line}")
        if protocol == "TCP" and fields["bytes"] != sent:
            raise RuntimeError(f"TCP byte counts disagree. Sent {sent}, received {fields['bytes']}")
        row = {"protocol": protocol, "target_mbps": rate, "sent_bytes": sent, **fields}
        row["mbps"] = fields["bytes"] * 8 / fields["usec"]
        if protocol == "UDP":
            udp_counts(row, size)
        return row
    raise RuntimeError(f"Missing {protocol} receiver report from source port {source}")


def summarize(rows):
    groups = {}
    for row in rows:
        groups.setdefault(row["target_mbps"], []).append(row)
    summary = []
    for rate, samples in groups.items():
        speeds = [row["mbps"] for row in samples]
        stats = {"protocol": samples[0]["protocol"], "target_mbps": rate,
                 "trials": len(samples), "median_mbps": median(speeds),
                 "min_mbps": min(speeds), "max_mbps": max(speeds)}
        if rate is not None:
            lost = sum(row["lost"] for row in samples)
            total = sum(row["total"] for row in samples)
            stats.update(lost=lost, total=total, loss_pct=100 * lost / total)
        summary.append(stats)
    return summary


def run(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("Source the ESP-IDF environment to use pyserial.") from exc
    version = subprocess.run(["iperf", "--version"], capture_output=True, text=True, timeout=5)
    if not re.search(r"iperf version 2\.", version.stdout + version.stderr, re.I):
        raise RuntimeError("This test needs the iperf 2 client")
    plan = ([] if args.only == "udp" else [None]) + ([] if args.only == "tcp" else args.udp_mbps)
    rows = []
    with serial.Serial(args.port, 115200, timeout=0.25, exclusive=True) as port:
        port.dtr = False
        print("Resetting the station and waiting for DHCP...", file=sys.stderr)
        target = ready(port)
        if len(plan) * args.repeat * (args.seconds + 1) + 6 > target["window"]:
            raise RuntimeError("Plan exceeds the receiver window. Use fewer runs or shorter tests.")
        print(f"Sending to {target['ip']} on channel {target['channel']} ({target['security']})",
              file=sys.stderr)
        out = sys.stderr if args.json else sys.stdout
        print("Trial  Test  Tx Mbps     RX Mbps    RX sec      Lost/total      Loss    Jitter ms", file=out)
        for trial in range(1, args.repeat + 1):
            for rate in plan:
                kind = "TCP" if rate is None else "UDP"
                source, sent = iperf(target, args.seconds, rate, args.udp_size)
                row = result(port, kind, source, sent, rate, args.udp_size, target["radio"])
                row["trial"] = trial
                rows.append(row)
                goal = "max" if rate is None else f"{rate:g}"
                line = (f"{trial:>5}  {kind}  {goal:>8}    {row['mbps']:>8.3f}    "
                        f"{row['usec'] / 1e6:>6.2f}")
                if rate is not None:
                    loss = f"{row['lost']}/{row['total']}"
                    line += (f"  {loss:>14}   {row['loss_pct']:>6.2f}%    "
                             f"{row['jitter_us'] / 1000:>8.3f}")
                print(line, file=out, flush=True)
    print(radio_summary(target["radio"]), file=out)
    require_mode(target["radio"], args.require, args.require_width)
    summary = summarize(rows)
    if args.repeat > 1:
        print("\nTest   Tx Mbps    Median RX      RX range (Mbps)    Overall loss", file=out)
        for item in summary:
            rate = item["target_mbps"]
            goal = "max" if rate is None else f"{rate:g}"
            line = (f"{item['protocol']}    {goal:>7}    {item['median_mbps']:>9.3f}    "
                    f"{item['min_mbps']:>8.3f}–{item['max_mbps']:<8.3f}")
            if rate is not None:
                line += f"      {item['loss_pct']:>6.2f}%"
            print(line, file=out)
    if args.json:
        print(json.dumps({"receiver": target, "seconds": args.seconds,
                          "udp_size": args.udp_size, "results": rows, "summary": summary}, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-p", "--port", default="/dev/ttyUSB0", help="ESP32 serial port")
    parser.add_argument("--only", choices=("both", "tcp", "udp"), default="both")
    parser.add_argument("--seconds", type=int, default=6, help="seconds per stream (default 6)")
    parser.add_argument("--repeat", type=int, default=1, help="number of trials")
    parser.add_argument("--udp-mbps", type=float, nargs="+", default=[1, 2, 4, 8],
                        help="target UDP rates in decimal Mbps")
    parser.add_argument("--udp-size", type=int, default=1200, help="UDP payload bytes (128–1472)")
    parser.add_argument("--json", action="store_true", help="write JSON results to stdout")
    parser.add_argument("--require", choices=("ht", "ampdu", "both-ampdu"),
                        help="require HT traffic both ways, also RX aggregation, or aggregation both ways")
    parser.add_argument("--require-width", type=int, choices=(20, 40),
                        help="require this negotiated HT width in MHz and bidirectional HT traffic")
    args = parser.parse_args()
    if args.seconds < 1 or args.repeat < 1 or not 128 <= args.udp_size <= 1472:
        parser.error("Use positive seconds and repeats, and a UDP size of 128–1472 bytes.")
    if any(not math.isfinite(r) or r < 0.01 or r > 54 for r in args.udp_mbps):
        parser.error("Use a UDP target from 0.01 through 54 Mbps.")
    try:
        run(args)
    except (RuntimeError, OSError, ValueError, subprocess.TimeoutExpired) as error:
        sys.exit(f"FAIL  {error}")


if __name__ == "__main__":
    main()
