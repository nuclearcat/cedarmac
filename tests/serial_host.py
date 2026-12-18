#!/usr/bin/env python3
"""Exercise the serial milestones without a board or pyserial."""
from contextlib import redirect_stdout
from io import StringIO
from unittest.mock import patch

from serial_test import monitor


class Log:
    def __init__(self, lines):
        self.lines = iter(lines)

    def reset_input_buffer(self):
        pass

    def readline(self):
        return next(self.lines).encode()


def reached(lines, expect="ht"):
    with patch("serial_test.time.sleep"), redirect_stdout(StringIO()):
        try:
            monitor(Log(lines), expect, 1, "wpa2")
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
    probe.assert_called_once_with("192.0.2.42")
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
