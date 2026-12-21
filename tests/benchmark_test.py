#!/usr/bin/env python3
"""Check the benchmark receiver on loopback, without a board or iPerf installation."""
import socket
import struct
import subprocess
import sys
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from benchmark import board_lines, radio_event, radio_summary, require_mode, summarize, udp_counts
from ht_echo import check_status, echo, sleep_budget


def check_echo():
    class Replies:
        def __init__(self, error=None):
            self.error = error
            self.queue = []

        def send(self, packet):
            assert packet[:2] == b"\x08\x00" and len(packet) <= 1480
            reply = b"\0" + packet[1:]
            if self.error == "drop":
                self.error = None
                return
            if self.error == "duplicate":
                self.queue.append(reply)
            if self.error == "damage":
                reply = reply[:-1] + bytes([reply[-1] ^ 1])
            self.queue.append(reply)

        def recv(self, size):
            return self.queue.pop()[:size]  # Exercise reordering in every burst.

    class Buffered(Replies):
        sends = polls = 0
        fault = None

        def send(self, packet):
            super().send(packet)
            self.sends += 1
            if self.sends == 12:
                self.last = self.queue.pop()

        def poll(self):
            self.polls += 1
            if self.polls == 4:  # Two bursts and the usual final wait have passed.
                if self.fault == "duplicate":
                    self.queue.append(self.last)
                if self.fault == "damage":
                    self.last = self.last[:-1] + bytes([self.last[-1] ^ 1])
                self.queue.append(self.last)

    with patch("ht_echo.select.select", lambda r, w, x, t: (r[0].queue, [], [])), redirect_stdout(StringIO()):
        for size in (6, 12, 24):
            assert echo(Replies(), size) == 0
        # Compare the same traffic volume in different size bursts.
        for size, gap in ((3, 0.05), (4, 1 / 15), (6, 0.1), (12, 0.2)):
            gaps = []

            def ready(readers, _write, _errors, timeout):
                if not readers[0].queue:
                    gaps.append(timeout)
                return readers[0].queue, [], []

            with patch("ht_echo.time.monotonic", return_value=0), patch("ht_echo.select.select", ready):
                assert echo(Replies(), burst_size=size, count=12) == 0
            assert gaps == [gap] * (12 // size) + [0.8]
        assert echo(Replies(), burst_size=1, count=10, interval=1.15) == 0
        # Two twenty-packet trains with replies in reverse order. Advance
        # the clock only between individual sends and receives.
        clock = [0.0]

        class Timed(Replies):
            def send(self, packet):
                clock[0] += 0.001
                super().send(packet)

            def recv(self, size):
                clock[0] += 0.001
                return super().recv(size)

        times = []
        with patch("ht_echo.time.monotonic", side_effect=lambda: clock[0]), redirect_stdout(StringIO()) as report:
            assert echo(Timed(), burst_size=20, count=40, timings=times) == 0
        assert times[0] == (0, 0, 1472, 0, 39000) and times[19] == (19, 19, 1469, 19000, 20000)
        assert times[20] == (20, 0, 128, 40000, 79000) and len(times) == 40
        assert "median 20.00, p95 37.00, max 39.00" in report.getvalue()
        polls = []
        assert echo(Replies(), 24, 7200, lambda: polls.append(1)) == 0
        assert len(polls) == 301
        assert echo(Replies("drop")) == 1
        with redirect_stdout(StringIO()) as report:
            assert echo(Replies("drop"), count=12, extra_wait=1.024) == 1
        assert "peak unanswered 7." in report.getvalue()
        # Position counts include losses beyond the first 24 sequence numbers.
        class DropFirst(Replies):
            def send(self, packet):
                if int.from_bytes(packet[6:8], "big") % 3:
                    super().send(packet)

        with redirect_stdout(StringIO()) as report:
            assert echo(DropFirst(), burst_size=3, count=90) == 30
        assert "Missing replies by burst position (zero-based) {0: 30}" in report.getvalue()
        a = Buffered()
        assert echo(a, count=12, poll=a.poll) == 1 and a.polls == 3
        b = Buffered()
        with redirect_stdout(StringIO()) as report:
            assert echo(b, count=12, poll=b.poll, extra_wait=1.024) == 0
        assert b.sends == 12 and b.polls == 4 and "1 late reply during" in report.getvalue()
        assert "peak unanswered 6." in report.getvalue()
        polls.clear()
        assert echo(Replies(), count=12, poll=lambda: polls.append(1), extra_wait=1.024) == 0
        assert len(polls) == 3
        for error in ("duplicate", "damage"):
            delayed = Buffered()
            delayed.fault = error
            for peer, poll in ((Replies(error), None), (delayed, delayed.poll)):
                try:
                    echo(peer, count=12, poll=poll, extra_wait=1.024)
                except RuntimeError as exc:
                    assert error in str(exc).lower()
                else:
                    raise AssertionError(f"Missed {error}")
    print("PASS  Echo bursts check full payloads, MTU, reordering, loss, duplicates and corruption")
    print("PASS  Late echo replies get one bounded modem sleep interval without retransmission")
    print("PASS  Echo latency matches replies by sequence and uses the nearest-rank 95th percentile")


def check_echo_status():
    class SerialLog:
        def __init__(self, *lines):
            self.lines = list(lines)

        @property
        def in_waiting(self):
            return len(self.lines)

        def readline(self):
            return self.lines.pop(0).encode()

    def stats(n):
        return f"cedarmac: TX A-MPDU pairs {n}, members acknowledged {2*n}, partial 0, missed 0"

    radio = {}
    check_status(SerialLog(), radio)
    check_status(SerialLog(stats(2), stats(3)), radio)
    assert radio["tx_members_acked"] == 6
    check_status(SerialLog("other output", stats(5)), radio, final=True)
    assert radio["tx_members_acked"] == 10
    burst = "cedarmac: TX A-MPDU bursts 6, members 19, acknowledged 17, partial 1, missed 0"
    check_status(SerialLog("other output", burst), radio, final=True)
    assert radio["tx_members_acked"] == 17 and radio["tx_bursts"] == 6
    for fault in ("cedarmac: ESP32 station reboot", "cedarmac: Link lost", "resuming scan"):
        try:
            check_status(SerialLog(stats(6), fault), radio)
        except RuntimeError:
            pass
        else:
            raise AssertionError(f"Ignored {fault}")
    print("PASS  Long echo tests drain serial, detect link changes and wait for the final counters")


def check_radio():
    class Reset:
        def readline(self):
            return b"cedarmac: Link lost (code 2), resuming scan"

    assert "Link lost" in next(board_lines(Reset(), 1, joining=True))
    try:
        next(board_lines(Reset(), 1))
    except RuntimeError:
        pass
    else:
        raise AssertionError("A link loss during measurement should fail")
    radio = {}
    assert sleep_budget(radio) == 0
    for policy, beacon, listen, expected in (("off", 100, 10, 0), ("min", 100, 10, 0),
                                              ("max", 100, 10, 1.024), ("max", 0, 10, 0),
                                              ("max", 100, 65535, 4.9152)):
        radio_event(radio, f"cedarmac: Modem sleep {policy}, beacon interval {beacon} TU, "
                           f"listen interval {listen}")
        assert sleep_budget(radio) == expected
    radio_event(radio, "cedarmac: Found test")
    assert sleep_budget(radio) == 0
    for line in ("HT20 negotiated, AP MCS mask 0xff", "HT RX delivered MCS0, 20 MHz, long GI",
                 "HT TX acknowledged MCS3", "RX Block ACK TID 0, window 8"):
        radio_event(radio, line)
    require_mode(radio, "ht")
    assert radio["first_rx_mcs"] == 0 and radio["ba_window"] == 8
    assert radio["first_tx_mcs"] == 3 and "first_tx_mhz" not in radio
    require_mode(radio, "ht", 20)
    assert "first HT TX MCS3" in radio_summary(radio)
    try:
        require_mode(radio, None, 40)
    except RuntimeError:
        pass
    else:
        raise AssertionError("An HT20 fallback should fail a requested HT40 comparison")
    radio_event(radio, "HT40 negotiated, AP MCS mask 0xff")
    radio_event(radio, "HT TX acknowledged MCS4, 40 MHz, short GI")
    assert radio["first_tx_mcs"] == 4 and radio["first_tx_mhz"] == 40 and radio["first_tx_gi"] == "short"
    require_mode(radio, None, 40)
    assert "TX MCS4 at 40 MHz with short GI" in radio_summary(radio)
    assert "RX MCS0 at 20 MHz with long GI" in radio_summary(radio)
    try:
        require_mode(radio, "ampdu")
    except RuntimeError:
        pass
    else:
        raise AssertionError("An agreement alone cannot verify aggregated traffic")
    radio_event(radio, "RX A-MPDU member delivered at MCS7")
    radio_event(radio, "HT TX ACK 38, missed 3, HT RX data 25, RX MCS mask 0xe1, TX MCS mask 0x1a")
    radio_event(radio, "RX A-MPDU members 12, A-MSDUs 1, BA window 8, delayed 8, duplicate 1, "
                       "skipped 3, no memory 2, chains 42, invalid 5, netif drops 6")
    assert radio["delayed"] == 8 and radio["skipped"] == 3 and radio["no_memory"] == 2
    assert radio["rx_invalid"] == 5 and radio["netif_drops"] == 6
    radio_event(radio, "data rate 65.0 Mbps, TX 99, retries 11, unconfirmed 1, collisions 0, "
                       "queue timeouts 0, handoff drops 7, waits 9, key retries 2")
    assert radio["tx_frames"] == 99 and radio["tx_retries"] == 11 and radio["tx_drops"] == 7
    assert radio["tx_waits"] == 9 and radio["tx_key_retries"] == 2
    require_mode(radio, "ampdu")
    assert radio["rx_mcs_mask"] == 0xe1 and radio["ampdu_members"] == 12
    assert radio["tx_mcs_mask"] == 0x1a
    radio_event(radio, "TX Block ACK TID 0, window 8, spacing code 0")
    radio_event(radio, "TX A-MPDU pairs 1, members acknowledged 0, partial 0, missed 1")
    assert radio["tx_ba_window"] == 8 and radio["tx_pairs_missed"] == 1
    assert radio["tx_bursts"] == 1 and radio["tx_members"] == 2
    try:
        require_mode(radio, "both-ampdu")
    except RuntimeError:
        pass
    else:
        raise AssertionError("An attempted A-MPDU without a Block ACK should fail")
    radio_event(radio, "TX A-MPDU Block ACK received for 1 of 2 members")
    require_mode(radio, "both-ampdu")
    radio_event(radio, "cedarmac: Found test")
    assert not radio
    assert "No HT" in radio_summary(radio)
    radio_event(radio, "TX A-MPDU Block ACK received for 5 of 3 members")
    assert "tx_ampdu" not in radio
    radio_event(radio, "TX A-MPDU Block ACK received for 5 of 6 members")
    radio_event(radio, "TX A-MPDU bursts 4, members 20, acknowledged 15, partial 1, missed 1")
    assert radio["tx_ampdu"] and radio["tx_bursts"] == 4 and radio["tx_members"] == 20
    assert radio["tx_members_acked"] == 15 and radio["tx_bursts_partial"] == radio["tx_bursts_missed"] == 1
    print("PASS  Benchmark requires observed HT and A-MPDU data on the current association")


def client_counts():
    # Four of five logical datagrams arrived. The first two FINs were
    # dropped, so the receiver observed -7 instead of -5 as the final ID.
    row = {"protocol": "UDP", "target_mbps": 1, "mbps": 0.8, "sent_bytes": 6000,
           "bytes": 4800, "total": 7, "lost": 3}
    udp_counts(row, 1200)
    assert row["fin_retries"] == 2 and row["total"] == 5 and row["lost"] == 1
    summary, = summarize([row, {**row, "mbps": 1, "total": 15, "lost": 0}])
    assert summary["median_mbps"] == 0.9 and summary["loss_pct"] == 5
    try:
        udp_counts({**row, "bytes": 8000}, 1200)
    except RuntimeError:
        pass
    else:
        raise AssertionError("Inconsistent packet sizes accepted")


def main():
    check_radio()
    client_counts()
    with socket.socket() as tcp, socket.socket(type=socket.SOCK_DGRAM) as udp:
        tcp.bind(("127.0.0.1", 0))
        addr = tcp.getsockname()
        udp.bind(addr)
    with subprocess.Popen([sys.argv[1], str(addr[1])], stdout=subprocess.PIPE, text=True) as rx:
        assert rx.stdout.readline().startswith("BENCH READY ip=127.0.0.1 ")
        with socket.create_connection(addr, timeout=2) as stream:
            stream.sendall(bytes(16387))
            stream.shutdown(socket.SHUT_WR)
            assert stream.recv(1) == b""
        with socket.socket(type=socket.SOCK_DGRAM) as client:
            client.settimeout(2)
            client.connect(addr)

            def send(seq):
                header = struct.pack("!iIIi", seq, 123, 1000 * abs(seq), -1 if seq < 0 else 0)
                client.send(header.ljust(1200, b"\x00"))

            client.send(b"short")
            send(-1)  # No valid stream yet.
            for seq in (1, 3, 3, 2, -5):
                send(seq)
            reply = client.recv(2048)
            words = struct.unpack("!32I", reply)
            assert words[4:7] == (0x80000000, 0, 4800)
            assert words[9:12] == (1, 1, 5)  # One missing, one reordered.
            send(-6)
            assert client.recv(2048) == reply  # Lost acknowledgement, same statistics.
            for seq in (1, 2, -3):
                send(seq)
            words = struct.unpack("!32I", client.recv(2048))
            assert words[6] == 3600 and words[9:12] == (0, 0, 3)
            # A quiet UDP sender must let the listener return to TCP.
            # Resume with a burst longer than a single 32-read batch.
            for seq in range(1, 17):
                send(seq)
            with socket.create_connection(addr, timeout=1) as stream:
                stream.sendall(bytes(4097))
                stream.shutdown(socket.SHUT_WR)
                assert stream.recv(1) == b""
            for seq in range(17, 64):
                send(seq)
            send(-64)
            words = struct.unpack("!32I", client.recv(2048))
            assert words[6] == 64 * 1200 and words[9:12] == (0, 0, 64)
        output, _ = rx.communicate(timeout=6)
        assert rx.returncode == 0 and "BENCH ERROR" not in output, output
        assert "BENCH TCP bytes=16387 " in output, output
        assert "BENCH TCP bytes=4097 " in output
        assert output.count("BENCH UDP ") == 3 and "total=5 lost=1 reordered=1 ignored=1" in output
        assert output.endswith("BENCH CLOSED\n"), output
    print("PASS  Benchmark TCP bytes, UDP gaps, duplicates, reordering, FIN retry and expiry")
    print("PASS  UDP bursts span receive batches and a paused sender leaves TCP available")


if __name__ == "__main__":
    check_echo()
    check_echo_status()
    main()
