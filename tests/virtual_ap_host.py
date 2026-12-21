#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise dual-network test setup and error paths without radios or serial ports."""
from contextlib import redirect_stderr
from io import BytesIO, StringIO
from unittest.mock import patch

from openwrt_client import check_routes
from virtual_ap import LocalClient, options, second_client


def fail(fn, *args):
    try:
        fn(*args)
    except RuntimeError:
        return
    raise AssertionError("invalid virtual AP test result accepted")


ports = ["--cedar", "board-a", "--reference", "board-b"]
remote = ["--openwrt-ssh", "root@lab", "--openwrt-phy", "phy1"]
args = options(ports + remote + ["--channel", "1", "--joins", "10"])
with redirect_stderr(StringIO()):
    for flags in (remote[:2], remote[2:], remote + ["--wifi-device", "wlan0"],
                  remote + ["--joins", "0"], remote + ["--joins", "21"],
                  ["--openwrt-ssh", "-bad", "--openwrt-phy", "phy1"],
                  ["--openwrt-ssh", "lab", "--openwrt-phy", "wlan0"],
                  ["--rekey"], ["--second-pair"], ["--joins", "2"]):
        try:
            options(ports + flags)
        except SystemExit as error:
            assert error.code == 2
        else:
            raise AssertionError("invalid station options accepted")

with second_client(options(ports), None, 5, None) as client:
    assert client is None
check_routes("ROUTES 192.168.1.0/24 10.0.0.0/8")
for route in ("bad", "192.168.5.1", "192.168.4.0/24", "192.168.0.0/16"):
    fail(check_routes, f"ROUTES {route}")
print("PASS  Dual AP peer selection, repeated joins and remote subnet conflicts")


def session(replies, *, abort=False, status=0):
    auth = b"01234567" + b"a" * 24 + b"b" * 24
    with patch("openwrt_client.subprocess.Popen") as launch, patch("openwrt_client.select.select",
                                                                  return_value=([1], [], [])):
        peer = launch.return_value.__enter__.return_value
        peer.stdout = BytesIO(replies)
        peer.stdin = BytesIO()
        peer.returncode = status
        try:
            with second_client(args, "02:00:00:00:00:01", 5, auth) as client:
                if abort:
                    raise KeyboardInterrupt()
                client.ping()
        finally:
            peer.communicate.assert_called_once_with(timeout=12)
        command = launch.call_args.args[0]
        assert command[:2] == ["ssh", "-T"] and command[-2] == "root@lab"
        assert "StrictHostKeyChecking=yes" in command
        start, ping, end = peer.stdin.getvalue().splitlines()
        fields = start.split()
        assert fields[:4] == [b"phy1", b"2412", b"5", b"02:00:00:00:00:01"]
        assert bytes.fromhex(fields[4].decode()) == b"link-5-01234567"
        assert len(fields[5]) == 64 and fields[5].decode() not in " ".join(command)
        assert auth[32:] not in start and [ping, end] == [b"ping", b"exit"]


success = b"ROUTES 10.0.0.0/8\nUP 5\nPONG\nDONE\n"
session(success)
for replies in (b"ROUTES 192.168.5.0/24\n", b"ROUTES\nFAIL channel\n",
                b"ROUTES\nUP 4\n", b"ROUTES\nUP 5\nFAIL loss\n",
                success.replace(b"DONE", b"FAIL reconnect")):
    fail(session, replies)
fail(lambda: session(success, status=1))
try:
    session(success.replace(b"PONG", b"LOSS 4"))
except RuntimeError as error:
    assert "4/5 gateway ping replies" in str(error)
else:
    raise AssertionError("OpenWrt partial loss accepted")
try:
    session(success, abort=True)
except KeyboardInterrupt:
    pass
else:
    raise AssertionError("the SSH test swallowed an interruption")
print("PASS  OpenWrt test profile travels over stdin, failures and interruption close the SSH pipe")


def receive(packets):
    with patch("virtual_ap.socket.socket") as bind:
        sock = bind.return_value.__enter__.return_value
        sock.recvfrom.side_effect = packets + [TimeoutError()]
        with LocalClient("test", 4).receiving():
            pass


frames = [(b"cedar" + bytes([i]), ("192.168.4.1", 40713)) for i in range(8)]
receive(frames)
fail(receive, frames[:-1] + frames[:1])
fail(receive, frames + [(b"cedar\x00", ("192.168.5.1", 40713))])
print("PASS  A local dual AP receiver needs eight unique broadcasts from its own gateway")
