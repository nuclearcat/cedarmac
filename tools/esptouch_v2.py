#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Provision an ESPTouch v2 receiver from an associated Linux Wi-Fi laptop."""
import argparse
from contextlib import ExitStack
import errno
import getpass
import re
import secrets
import select
import socket
import subprocess
import sys
import time
import warnings

from cryptography.hazmat.primitives import padding
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes


def crc8(data):
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x8c if crc & 1 else 0)
    return crc


def blocks(data, width=5):
    # Binary blocks use five data bytes and a CRC. Six 7-bit characters
    # instead leave the last bit plane free for a six-bit checksum.
    for pos in range(0, len(data), width):
        chunk = data[pos:pos + width]
        chunk += bytes(secrets.randbelow(127) for _ in range(width - len(chunk)))
        crc = crc8(chunk)
        if width == 5:
            chunk += bytes([crc])
        planes = [sum(((b >> bit) & 1) << (5 - i) for i, b in enumerate(chunk))
                  for bit in range(8)]
        if width == 6:
            planes[7] = crc & 63
        yield [64 + 128 * bit + value for bit, value in enumerate(planes)]


def encode(ssid, bssid, password, key, mark, reserved=b""):
    """Return UDP payload sizes for one encrypted setup, including its guide."""
    if not 1 <= len(ssid) <= 32 or b"\0" in ssid or len(bssid) != 6:
        raise ValueError("Invalid Wi-Fi network identifier")
    if b"\0" in password or not (8 <= len(password) <= 63 or re.fullmatch(rb"[a-fA-F0-9]{64}", password)):
        raise ValueError("Expected a WPA passphrase or a 64-digit hexadecimal PSK")
    if len(key) != 16 or b"\0" in key:
        raise ValueError("The device setup key must contain 16 nonzero bytes")
    if mark not in range(4) or len(reserved) > 64:
        raise ValueError("Invalid reply port or reserved data")

    def descriptor(value):
        return len(value) | (0 if value.isascii() else 128)

    header = bytes([descriptor(ssid), descriptor(password), descriptor(reserved),
                    crc8(bssid), 1 | (2 << 1) | (mark << 3)])
    # Mode 2 carries four five-byte blocks. The first 16 bytes form the IV.
    iv_field = secrets.token_bytes(20)
    pad = padding.PKCS7(128).padder()
    plain = pad.update(password + reserved) + pad.finalize()
    encrypt = Cipher(algorithms.AES(key), modes.CBC(iv_field[:16])).encryptor()
    ciphertext = encrypt.update(plain) + encrypt.finalize()
    fields = [*blocks(header), *blocks(ciphertext), *blocks(iv_field),
              *blocks(ssid, 6 if ssid.isascii() else 5)]
    sizes = [1048, 1071 + len(fields)] * 2
    for seq, planes in enumerate(fields):
        if seq:
            sizes.extend([127 + seq] * 3)
        sizes.extend(planes)
    return sizes


def wifi_link(interface):
    """Read only the current association. iw escapes non-printable SSID bytes."""
    socket.if_nametoindex(interface)
    link = subprocess.run(["iw", "dev", interface, "link"], stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, timeout=3)
    ap = re.search(rb"^Connected to ([0-9a-fA-F:]{17}) ", link.stdout, re.M)
    name = re.search(rb"^\s*SSID: (.+)$", link.stdout, re.M)
    band = re.search(rb"^\s*freq: 24\d\d\b", link.stdout, re.M)
    if link.returncode or not ap or not name or not band:
        raise RuntimeError("Connect the selected Wi-Fi interface to a 2.4 GHz AP first")
    ssid = re.sub(rb"\\x([0-9a-fA-F]{2})", lambda m: bytes([int(m[1], 16)]), name[1])
    return ssid, bytes.fromhex(ap[1].decode().replace(":", ""))


def wait_for(port, message, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        line = port.readline()
        if message in line:
            return
        if b"Setup failed" in line or b"Guru Meditation" in line:
            raise RuntimeError("The board stopped during provisioning")
    raise TimeoutError("Missing receiver confirmation on USB")


def temporary_key():
    return bytes(33 + secrets.randbelow(94) for _ in range(16))


def start_example(port, key):
    port.dtr = False
    port.rts = True
    time.sleep(0.15)
    port.reset_input_buffer()
    port.rts = False
    wait_for(port, b"SCV2 READY", 8)
    port.write(key + b"\n")
    wait_for(port, b"SCV2 LISTENING", 8)


def exchange(udp, interface, network, sizes, mark, port, timeout):
    # With the USB example we know when the receiver has the profile.
    # Leave airtime for its join and DHCP, then verify both ends of the reply.
    readers = [udp] if port is None else [udp, port]
    received = replied = False
    finished = port is None
    end = time.monotonic() + timeout
    index = 0
    next_send = 0
    while time.monotonic() < end:
        if not received and time.monotonic() >= next_send:
            if index == 0 and wifi_link(interface) != network:
                raise RuntimeError("Wi-Fi association changed, stopped setup")
            udp.sendto(bytes(sizes[index]), ("255.255.255.255", 7001))
            index = (index + 1) % len(sizes)
            next_send = time.monotonic() + 0.015
        wake = end if received else min(end, next_send)
        ready, _, _ = select.select(readers, [], [], max(0, wake - time.monotonic()))
        if port in ready:
            line = port.readline()
            if b"Received settings" in line and not received:
                print("Settings received, waiting for the board to join", flush=True)
                received = True
                end = time.monotonic() + 18
            elif b"Associated with AP" in line:
                print("Board associated", flush=True)
            elif b"Connected, IPv4 ready, replies sent" in line:
                finished = True
            elif b"IPv4 ready" in line:
                print("Board has an IPv4 address", flush=True)
            elif b"Setup failed" in line or b"Guru Meditation" in line:
                raise RuntimeError("The board stopped during provisioning")
        if udp in ready:
            reply = udp.recv(64)
            if (len(reply) == 7 and reply[0] == mark and not reply[1] & 1 and any(reply[1:])
                    and (port is None or received)):
                replied = True
        if replied and finished:
            return
    if finished and received:
        raise TimeoutError("The board sent replies, but none arrived on this Wi-Fi interface")
    if received:
        raise TimeoutError("The board received settings but did not finish joining and sending replies")
    raise TimeoutError("No ESPTouch v2 confirmation. Check the AP, setup key and receiver mode.")


def send(interface, network, password, key, port=None, timeout=60):
    # Only the selected interface can carry the setup or its acknowledgment.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        udp.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, interface.encode() + b"\0")
        udp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        for mark in range(4):
            try:
                udp.bind(("", 18266 + mark * 10000))
                break
            except OSError as exc:
                if exc.errno != errno.EADDRINUSE or mark == 3:
                    raise
        sizes = encode(*network, password, key, mark)
        if port is not None:
            start_example(port, key)
        print("Starting encrypted ESPTouch v2", flush=True)
        exchange(udp, interface, network, sizes, mark, port, timeout)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-i", "--interface", required=True, help="associated 2.4 GHz Wi-Fi interface")
    parser.add_argument("-p", "--port", help="reset the CedarMAC v2 example and supply a one-time key over USB")
    args = parser.parse_args()
    if not sys.stdin.isatty():
        parser.error("use an interactive terminal for hidden input")
    warnings.simplefilter("error", getpass.GetPassWarning)
    network = wifi_link(args.interface)
    password = getpass.getpass("Passphrase for the connected Wi-Fi network: ").encode()
    with ExitStack() as stack:
        port = None
        if args.port:
            import serial
            key = temporary_key()
            port = stack.enter_context(serial.Serial(args.port, 115200, timeout=0.2,
                                                    write_timeout=2, exclusive=True))
        else:
            key = getpass.getpass("Device setup key (16 bytes): ").encode()
        send(args.interface, network, password, key, port)
    print("Received ESPTouch v2 acknowledgment")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired, EOFError,
            getpass.GetPassWarning, ImportError) as exc:
        sys.exit(str(exc))
    except KeyboardInterrupt:
        sys.exit("Stopped setup")
