#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create a private relay identity, build signed apps and perform the first USB install."""
import argparse
import csv
from datetime import datetime, timedelta, timezone
import hashlib
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import warnings
from getpass import GetPassWarning

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

from provision import HERE, profile, prompt

PRIVATE = HERE / ".relay-private"
PROJECT = HERE / "managed"
BUILD = HERE / "build-managed"
APP = "cedar_relay.bin"


def run(*args, cwd=HERE, quiet=False):
    subprocess.run(args, check=True, cwd=cwd,
                   stdout=subprocess.DEVNULL if quiet else None)


def private_key(key):
    return key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL,
                             serialization.NoEncryption())


def certificate(key):
    # The browser and the firmware updater use independent key pairs.
    now = datetime.now(timezone.utc)
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "relay.local")])
    return (x509.CertificateBuilder().subject_name(name).issuer_name(name)
            .public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now - timedelta(days=1)).not_valid_after(now + timedelta(days=1825))
            .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
            .add_extension(x509.SubjectAlternativeName([x509.DNSName("relay.local")]), critical=False)
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
            .sign(key, hashes.SHA256()))


def layout():
    with (PROJECT / "partitions.csv").open() as stream:
        for row in csv.reader(stream, skipinitialspace=True):
            if row and row[:3] == ["relaycfg", "data", "nvs"]:
                return int(row[3], 0), int(row[4], 0)
    raise SystemExit("Missing private settings partition")


def initialize(wire, *, stick=False, generated=None):
    if PRIVATE.exists() or PRIVATE.is_symlink():
        raise SystemExit("Private identity already exists. Keep it for subsequent builds.")
    token = secrets.token_hex(16)
    tls_key = ec.generate_private_key(ec.SECP256R1())
    cert = certificate(tls_key)
    signing = ec.generate_private_key(ec.SECP256R1())
    _, size = layout()
    with tempfile.TemporaryDirectory(prefix=".relay-private-", dir=HERE) as tmp:
        directory = Path(tmp)
        # All generated files stay off the command line and out of the application.
        source = directory / "settings.csv"
        with source.open("x", newline="", encoding="ascii") as stream:
            rows = csv.writer(stream)
            rows.writerow(["key", "type", "encoding", "value"])
            rows.writerow(["relay", "namespace", "", ""])
            rows.writerow(["wifi", "data", "string", wire])
            rows.writerow(["token", "data", "hex2bin", hashlib.sha256(token.encode()).hexdigest()])
            rows.writerow(["cert", "data", "hex2bin", cert.public_bytes(serialization.Encoding.DER).hex()])
            rows.writerow(["tls", "data", "hex2bin",
                           tls_key.private_bytes(serialization.Encoding.DER,
                                                 serialization.PrivateFormat.TraditionalOpenSSL,
                                                 serialization.NoEncryption()).hex()])
        run(sys.executable, "-m", "esp_idf_nvs_partition_gen", "generate", source.name,
            "settings.bin", hex(size), cwd=directory, quiet=True)
        source.unlink()
        if (directory / "settings.bin").stat().st_size != size:
            raise SystemExit("Incorrect settings size")
        (directory / "signing.pem").write_bytes(private_key(signing))
        (directory / "relay.crt").write_bytes(cert.public_bytes(serialization.Encoding.PEM))
        (directory / "fingerprint.txt").write_text(cert.fingerprint(hashes.SHA256()).hex(":") + "\n")
        (directory / "admin.txt").write_text(token + "\n")
        (directory / "board.defaults").write_text("CONFIG_RELAY_STICKC_QUIET=" + ("y\n" if stick else "n\n"))
        if generated:
            (directory / "downstream.txt").write_text(generated[0].decode() + "\n" + generated[1] + "\n")
        for path in directory.iterdir():
            path.chmod(0o600)
        directory.rename(PRIVATE)
    print("Created .relay-private. Back it up securely. Never publish its contents.")


def build():
    signing = PRIVATE / "signing.pem"
    if not signing.is_file():
        raise SystemExit("Run manage.py init first or restore your private directory.")
    os.environ["IDF_COMPONENT_MANAGER"] = "1"
    run("idf.py", "-B", BUILD, "-D", f"SDKCONFIG={BUILD / 'sdkconfig'}", "build", cwd=PROJECT)
    run(sys.executable, "-m", "espsecure", "verify-signature", "--version", "1",
        "--keyfile", signing, BUILD / APP, quiet=True)
    print(f"Verified signed update in build-managed/{APP}")


def install(port, baud):
    offset, size = layout()
    settings = PRIVATE / "settings.bin"
    if settings.stat().st_size != size:
        raise SystemExit("Incorrect settings size")
    # This is deliberately a separate operation from a normal OTA build.
    run(sys.executable, "-m", "esptool", "--chip", "esp32", "--port", port, "--baud", str(baud),
        "write-flash", "@flash_args", hex(offset), settings, cwd=BUILD)


def main():
    os.umask(0o077)
    warnings.simplefilter("error", GetPassWarning)
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    init = commands.add_parser("init", help="Set up Wi-Fi and create a new private relay identity")
    init.add_argument("--channel", type=int, required=True, choices=range(1, 12))
    init.add_argument("--discovery-port", type=int, default=0)
    init.add_argument("--generate-ap", action="store_true", help="Create a new downstream name and passphrase")
    init.add_argument("--stickc", action="store_true", help="Only for the original M5StickC with AXP192 and MPU6886")
    commands.add_parser("build", help="Build the signed OTA application without touching the board")
    usb = commands.add_parser("install", help="Initial USB flash. Replaces firmware, partition table and settings.")
    usb.add_argument("--port", required=True)
    usb.add_argument("--baud", type=int, default=460800)
    args = parser.parse_args()
    if args.command == "init":
        upstream = prompt("Upstream")
        ap = (("relay-" + secrets.token_hex(4)).encode(), secrets.token_hex(12)) if args.generate_ap else prompt("Device")
        try:
            wire = profile(args.channel, args.discovery_port, upstream, ap)
        except ValueError as exc:
            parser.error(str(exc))
        initialize(wire, stick=args.stickc, generated=ap if args.generate_ap else None)
    else:
        build()
        if args.command == "install":
            install(args.port, args.baud)


if __name__ == "__main__":
    main()
