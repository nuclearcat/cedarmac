#!/usr/bin/env python3
"""Check a CedarMAC AP with one test client. Only print test milestones."""
import argparse
import re
import sys
import time
from contextlib import contextmanager


class Check:
    def __init__(self, security="wpa2", reconnect=False, require_wmm=False, require_ht=False,
                 require_station=False):
        self.security = "WPA2-CCMP" if security == "wpa2" else "open"
        self.required = 2 if reconnect else 1
        self.ready = self.leased = self.beacons = False
        self.aid = None
        self.phase = None
        self.pages = 0
        self.require_wmm = require_wmm or require_ht
        self.require_ht = require_ht
        self.qos = self.ht_tx = self.ht_rx = False
        self.require_station = require_station
        self.channel = self.station_channel = None
        self.joined = self.dhcp = self.gateway = False

    def station(self, line):
        discovery = re.search(r"cedarmac: Found \S+ on channel (\d+) via ", line)
        if "cedarmac: " in line and ("resuming scan" in line or discovery):
            if self.joined:
                raise RuntimeError("station rejoined during the AP check")
            self.station_channel = int(discovery[1]) if discovery else None
        elif "cedarmac: Associated, requesting DHCP" in line:
            if self.joined or not self.station_channel:
                raise RuntimeError("unexpected station association")
            self.joined = True
        elif self.joined and "wifi-test: DHCP address " in line:
            self.dhcp = True
        elif self.dhcp and re.search(r"wifi-test: Gateway ping received [1-3] of 3 replies", line):
            self.gateway = True
        if self.joined and self.channel and self.station_channel != self.channel:
            raise RuntimeError("station and AP chose different channels")

    def complete(self):
        return (self.beacons and self.pages >= self.required and
                (not self.require_station or self.gateway))

    def accept(self, line):
        if any(marker in line for marker in (
                "Guru Meditation", "ESP_ERROR_CHECK failed", "assert failed", "Rebooting...",
                "abort() was called", "DMA error flags", "Task watchdog got triggered", "Brownout")):
            raise RuntimeError("board reported a fault")
        if "wifi-test: CedarMAC for ESP32" in line and (self.ready or self.joined):
            raise RuntimeError("board restarted during the AP test")
        if self.require_station:
            self.station(line)
        if "cedarmac-ap: " not in line:
            return self.complete()
        message = line.split("cedarmac-ap: ", 1)[1]
        ready = re.match(r"Ready (\S+), channel (\d+), limit (\d+), DHCP server active", message)
        if ready:
            if self.ready:
                raise RuntimeError("board restarted during the AP test")
            if ready[1] != self.security or not 1 <= int(ready[2]) <= 11:
                raise RuntimeError("unexpected AP security or channel")
            self.ready = True
            self.channel = int(ready[2])
            if self.require_station and self.joined and self.station_channel != self.channel:
                raise RuntimeError("station and AP chose different channels")
            print("AP ready. Join the network and open http://192.168.4.1/", flush=True)
        elif not self.ready:
            return False
        elif re.match(r"Beacons [1-9]\d*,", message):
            self.beacons = True
        elif match := re.match(r"Client (\d+) (authenticated|associated|online|left)", message):
            aid, event = match.groups()
            if event == "authenticated":
                self.aid, self.phase = aid, event
                self.qos = self.ht_tx = self.ht_rx = False
            elif self.aid == aid:
                if event == "left":
                    self.phase = None
                elif event == "associated" and self.phase == "authenticated":
                    self.phase = event
                elif event == "online" and self.phase == "associated":
                    self.phase = event
                    print("Client online", flush=True)
        elif match := re.match(r"Client (\d+) acknowledged QoS data, TID [0-7], ", message):
            if self.phase == "online" and self.aid == match[1]:
                self.qos = True
                print("QoS data acknowledged", flush=True)
        elif match := re.fullmatch(r"Client (\d+) HT20 (RX delivered|TX acknowledged) MCS[0-7]",
                                  message.strip()):
            if self.phase == "online" and self.aid == match[1]:
                self.ht_tx |= match[2].startswith("TX")
                self.ht_rx |= match[2].startswith("RX")
                print("HT20", match[2], flush=True)
        elif message.startswith("DHCP lease issued") and self.phase == "online":
            self.leased = True
            print("DHCP lease issued", flush=True)
        elif (message.startswith("Served local test page") and self.leased and self.phase == "online"
              and (not self.require_station or self.dhcp)
              and (self.qos or not self.require_wmm)
              and ((self.ht_tx and self.ht_rx) or not self.require_ht)):
            self.pages += 1
            self.phase = "served"
            if self.pages < self.required:
                print("Page served. Disconnect, reconnect and reload the page.", flush=True)
        # A phone may retain its lease across reconnection. Each page must
        # still be served on a separate, successfully authorized association.
        return self.complete()


def read_port(port, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        yield port.readline().decode(errors="replace")


@contextmanager
def lines(args):
    if args.log:
        with open(args.log, encoding="utf-8", errors="replace") as log:
            yield log
    else:
        import serial
        with serial.Serial(args.port, 115200, exclusive=True, timeout=0.5) as port:
            port.dtr = False
            port.reset_input_buffer()
            port.rts = True
            time.sleep(0.12)
            port.rts = False
            yield read_port(port, args.timeout)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-p", "--port", default="/dev/ttyUSB0")
    parser.add_argument("--log", help="check an existing log without resetting the board")
    parser.add_argument("--security", choices=("open", "wpa2"), default="wpa2")
    parser.add_argument("--reconnect", action="store_true")
    parser.add_argument("--require-wmm", action="store_true",
                        help="require acknowledged QoS data on each tested association")
    parser.add_argument("--require-ht", action="store_true",
                        help="require WMM and both HT20 directions on each tested association")
    parser.add_argument("--require-station", action="store_true",
                        help="also require a stable same-channel uplink, DHCP and gateway reply")
    parser.add_argument("--timeout", type=float, default=180.0)
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("use a positive timeout")
    check = Check(args.security, args.reconnect, args.require_wmm, args.require_ht,
                  args.require_station)
    with lines(args) as stream:
        for line in stream:
            if check.accept(line):
                if args.require_station:
                    print("PASS  AP/STA shared channel, station DHCP and gateway")
                print(f"PASS  SoftAP discovery, {check.security}, DHCP and {check.pages} page visit(s)")
                return
    raise RuntimeError("missing AP startup, beacons, association, lease, page visit or requested uplink")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, ValueError, OSError) as error:
        sys.exit(f"FAIL  {error}")
