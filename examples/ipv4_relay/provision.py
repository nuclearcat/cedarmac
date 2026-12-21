#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Set two WPA2 profiles privately. USB is volatile, --save is for a private build."""
import argparse
import getpass
import ipaddress
from pathlib import Path
import sys
import time
import warnings

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "tools"))
from configure import derive_key, save


def profile(channel, port, upstream, ap):
    name, key = upstream
    relay_name, relay_key = ap
    if not 1 <= channel <= 11 or not 0 <= port <= 65535 or port in (67, 68):
        raise ValueError("Choose channel 1–11 and a non-DHCP UDP port")
    if any(not 1 <= len(s) <= 32 or b"\0" in s for s in (name, relay_name)):
        raise ValueError("Each SSID must use 1–32 bytes without NUL")
    if name == relay_name:
        raise ValueError("Give the relay a different SSID from the upstream network")
    if key == relay_key:
        raise ValueError("Use a separate passphrase for the relay")
    header = bytes((channel, port >> 8, port & 255, len(name), len(relay_name)))
    keys = derive_key(name, key) + derive_key(relay_name, relay_key)
    return (header + name + relay_name + keys).hex()


def prompt(label):
    return (getpass.getpass(label + " SSID (hidden) ").encode(),
            getpass.getpass(label + " WPA2 passphrase (hidden) "))


def read_address(board, label, timeout):
    prefix = (label + " IP ").encode()
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        line = board.readline().strip()
        if line.startswith(prefix):
            try:
                address = ipaddress.IPv4Address(line[len(prefix):].decode("ascii"))
            except ValueError:
                continue
            print(label, "IP", address, flush=True)
            return
    raise SystemExit(f"No {label.lower()} address reported yet. Check the channel, signal and DHCP.")


def upload(device, data, wait_client):
    import serial
    with serial.Serial(device, 115200, timeout=0.2, exclusive=True) as board:
        board.dtr = False
        board.rts = True
        time.sleep(0.15)
        board.reset_input_buffer()
        board.rts = False
        end = time.monotonic() + 8
        while time.monotonic() < end:
            if board.readline().strip() == b"CedarMAC IPv4 relay USB v1":
                break
        else:
            raise SystemExit("No USB profile prompt from the relay. Nothing sent.")
        wire = data.encode("ascii") + b"\n"
        for offset in range(0, len(wire), 24):
            board.write(wire[offset:offset + 24])
            time.sleep(0.02)
        read_address(board, "Relay", 60)
        if wait_client:
            print("Connect the client to the relay now.", flush=True)
            read_address(board, "Client", 120)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--port", help="USB serial port. Resets the board and configures RAM only.")
    mode.add_argument("--save", action="store_true", help="Write private relay.local.h for the next build")
    parser.add_argument("--channel", type=int, required=True, choices=range(1, 12))
    parser.add_argument("--discovery-port", type=int, default=0,
                        help="Forward UDP broadcasts to this destination port (default off)")
    parser.add_argument("--wait-client", action="store_true",
                        help="Also wait up to two minutes for the downstream client's lease")
    args = parser.parse_args()
    if args.wait_client and args.save:
        parser.error("--wait-client requires --port")
    warnings.simplefilter("error", getpass.GetPassWarning)
    try:
        data = profile(args.channel, args.discovery_port, prompt("Upstream"), prompt("Relay"))
    except ValueError as error:
        parser.error(str(error))
    if args.save:
        save(HERE / "relay.local.h", '// Private WPA2 keys. Keep the firmware private.\n'
             f'static const char saved_profile[] = "{data}";\n')
        print("Saved relay.local.h. Rebuild and reflash. Keys are readable from unencrypted flash.")
    else:
        upload(args.port, data, args.wait_client)


if __name__ == "__main__":
    main()
