#!/usr/bin/env python3
"""Check mixed-size echo replies and HT aggregation on a connected ESP32."""
import argparse
from collections import Counter
from math import ceil
from pathlib import Path
from statistics import median
import secrets
import select
import socket
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from benchmark import board_lines, radio_summary, ready, require_mode


# Exercise all four alignments up to a full 1500-byte IPv4 packet.
SIZES = (1472, 1471, 1470, 1469, 128, 512, 961, 1202)
TOTAL = 360
FINAL_WAIT = 0.8


def sleep_budget(radio):
    # Minimum sleep is capped at 512 ms. Maximum sleep can last up to
    # five seconds, rounded down to whole beacon periods by ps_beacon().
    if radio.get("sleep_policy") != "max":
        return 0
    beacon_us = radio["beacon_tu"] * 1024
    if not beacon_us:
        return 0
    periods = min(radio["listen_interval"], 5_000_000 // beacon_us)
    return periods * beacon_us / 1_000_000


def echo(sock, burst_size=6, count=TOTAL, poll=None, interval=None, extra_wait=0, *,
         require_all_sizes=True, timings=None):
    sent = {}
    sent_at = {}
    received = {}
    delays = []
    bursts = count // burst_size
    # The sleep check spaces individual requests over multiple DTIMs.
    gap = burst_size / 60 if interval is None else interval
    late = 0
    peak = 0
    # Preserve the normal observation window. If replies are still
    # outstanding, allow one scheduled nap without sending any retries.
    for burst in range(bursts + 2):
        if burst < bursts:
            wait = gap
        elif burst == bursts:
            wait = FINAL_WAIT
        elif extra_wait and len(received) < count:
            wait = extra_wait
        else:
            break
        deadline = time.monotonic() + wait
        if poll:
            poll()
        if burst < bursts:
            for index in range(burst_size):
                seq = burst * burst_size + index
                size = SIZES[seq % len(SIZES)]
                body = secrets.token_bytes(size)
                sent[seq] = body
                # Linux supplies the identifier and checksum on a ping socket.
                sock.send(struct.pack("!BBHHH", 8, 0, 0, 0, seq) + body)
                sent_at[seq] = time.monotonic()
            peak = max(peak, len(sent) - len(received))
        while (remaining := deadline - time.monotonic()) > 0:
            if not select.select([sock], [], [], remaining)[0]:
                break
            packet = sock.recv(1536)
            arrived = time.monotonic()
            if len(packet) < 8 or packet[:2] != b"\0\0":
                raise RuntimeError("Expected an ICMP echo reply")
            seq = struct.unpack_from("!H", packet, 6)[0]
            if sent.get(seq) != packet[8:]:
                raise RuntimeError(f"Unexpected or damaged reply {seq}")
            if seq in received:
                raise RuntimeError(f"Duplicate reply {seq}")
            received[seq] = arrived
            delays.append((arrived - sent_at[seq]) * 1000)
            if burst > bursts:
                late += 1
    if timings is not None:
        # No file I/O during the burst. Use one clock origin per trial,
        # including when the first request never received a reply.
        origin = sent_at[0]
        for seq, at in sent_at.items():
            reply = round((received[seq] - origin) * 1e6) if seq in received else None
            timings.append((seq, seq % burst_size, len(sent[seq]), round((at - origin) * 1e6), reply))
    missing_sequences = sorted(sent.keys() - received.keys())
    missing = Counter(len(sent[i]) for i in missing_sequences)
    if late:
        noun = "reply" if late == 1 else "replies"
        print(f"Received {late} late {noun} during the extra modem sleep interval")
    print(f"Verified {len(received)} of {len(sent)} replies, peak unanswered {peak}. "
          f"Missing by payload size {dict(missing)}")
    if delays:
        delays.sort()
        p95 = delays[ceil(len(delays) * 0.95) - 1]
        print(f"Reply time in ms, median {median(delays):.2f}, p95 {p95:.2f}, max {delays[-1]:.2f}")
    if missing:
        print("First missing sequences", missing_sequences[:24])
        if burst_size > 1:
            positions = Counter(seq % burst_size for seq in missing_sequences)
            print("Missing replies by burst position (zero-based)", dict(sorted(positions.items())))
    if (require_all_sizes or not missing) and {len(sent[i]) for i in received} != set(SIZES):
        raise RuntimeError("No valid reply for at least one payload size")
    return len(sent) - len(received)


def check_status(port, radio, final=False):
    # Long tests can fill the host's serial buffer. Drain it between
    # bursts and stop sending immediately if the association changes.
    if not final and not port.in_waiting:
        return
    for line in board_lines(port, 11 if final else 0.05, radio):
        if "cedarmac: ESP32 station " in line or "resuming scan" in line:
            raise RuntimeError("Station restarted or disconnected during the echo test")
        if final:
            if "TX A-MPDU bursts " in line or "TX A-MPDU pairs " in line:
                return
        elif not port.in_waiting:
            return
    if final:
        raise RuntimeError("Missing final TX A-MPDU counters. Enable TX aggregation and benchmarks.")


def run(args):
    import serial

    with serial.Serial(args.port, 115200, timeout=0.25, exclusive=True) as port:
        port.dtr = False
        target = ready(port)
        radio = target["radio"]
        extra_wait = sleep_budget(radio)
        if args.count / 60 + 18 + extra_wait > target["window"]:
            raise RuntimeError("Echo test exceeds the receiver window. Reduce --count.")
        before = radio.get("tx_members_acked", 0)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_ICMP) as sock:
            sock.connect((target["ip"], 0))
            lost = echo(sock, args.burst, args.count, lambda: check_status(port, radio),
                        extra_wait=extra_wait)
        check_status(port, radio, final=True)
        print(radio_summary(radio))
        require_mode(radio, "both-ampdu", args.require_width)
        if radio.get("tx_members_acked", 0) <= before:
            raise RuntimeError("No additional outgoing A-MPDU members acknowledged")
        print(f"Radio reported {radio['tx_members_acked']} members acknowledged "
              f"in {radio['tx_bursts']} outgoing bursts since association")
        print("Latest counters", {key: radio[key] for key in (
            "ht_rx", "skipped", "no_memory", "rx_invalid", "netif_drops",
            "tx_frames", "tx_retries", "tx_unconfirmed", "tx_drops", "tx_waits") if key in radio})
        if lost > args.allow_loss:
            raise RuntimeError(f"Missing replies {lost}, allowed {args.allow_loss}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-p", "--port", default="/dev/ttyUSB0")
    parser.add_argument("--burst", type=int, choices=(6, 12, 24), default=6, help="packets per burst")
    parser.add_argument("--count", type=int, default=TOTAL, help="total echo requests (default 360)")
    parser.add_argument("--require-width", type=int, choices=(20, 40), help="required negotiated HT width")
    parser.add_argument("--allow-loss", type=int, default=0, help="maximum missing replies")
    args = parser.parse_args()
    if not len(SIZES) <= args.count <= 65536 or args.count % args.burst:
        parser.error("--count must cover every payload size and be a multiple of --burst, up to 65536")
    if not 0 <= args.allow_loss < args.count:
        parser.error("--allow-loss must be nonnegative and less than --count")
    try:
        run(args)
    except (ImportError, RuntimeError, OSError) as error:
        sys.exit(f"FAIL  {error}")
    print("PASS  Mixed-size ICMP replies and bidirectional A-MPDU traffic")
