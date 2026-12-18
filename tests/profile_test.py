#!/usr/bin/env python3
"""Exercise configuration with a public WPA test vector in a temporary directory."""
import contextlib
import io
from pathlib import Path
import stat
import sys
import tempfile
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import configure
import prepare_wpa


def main():
    key = bytes.fromhex("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e")
    assert configure.derive_key(b"IEEE", "password") == key
    assert configure.derive_key(b"test", key.hex()) == key
    for invalid in ("short", "not\tprintable", "x" * 64, "a" * 65):
        try:
            configure.derive_key(b"IEEE", invalid)
        except ValueError:
            continue
        raise AssertionError("Invalid passphrase accepted")

    with tempfile.TemporaryDirectory() as tmp:
        local = Path(tmp) / "wifi.local.h"
        output = io.StringIO()
        with patch.object(configure, "LOCAL", local), patch("sys.argv", ["configure.py", "IEEE"]), \
                patch("getpass.getpass", return_value="password"), contextlib.redirect_stdout(output):
            configure.main()
        assert stat.S_IMODE(local.stat().st_mode) == 0o600
        encoded = ", ".join(f"0x{b:02x}" for b in key)
        assert "password" not in local.read_text() + output.getvalue()
        assert "TEST_SECURITY PERSONAL_WPA2" in local.read_text()
        assert encoded in local.read_text() and encoded not in output.getvalue()
        ap = Path(tmp) / "softap.local.h"
        station = local.read_bytes()
        with patch.object(configure, "LOCAL", local), patch.object(configure, "AP_LOCAL", ap), \
                patch("sys.argv", ["configure.py", "--softap"]), \
                patch("getpass.getpass", side_effect=["IEEE", "password"]), \
                contextlib.redirect_stdout(output):
            configure.main()
        assert stat.S_IMODE(ap.stat().st_mode) == 0o600 and local.read_bytes() == station
        assert "SOFTAP_CHANNEL 6" in ap.read_text() and encoded in ap.read_text()
        assert "password" not in ap.read_text() and "IEEE" not in output.getvalue()
        assert encoded not in output.getvalue()
        for invalid in ("", "x" * 33, "é" * 17, "name\n"):
            with patch("sys.argv", ["configure.py"]), patch.object(configure, "LOCAL", local), \
                    patch("getpass.getpass", side_effect=[invalid]) as prompt, \
                    contextlib.redirect_stderr(io.StringIO()):
                try:
                    configure.main()
                except SystemExit as err:
                    assert err.code == 2
                else:
                    raise AssertionError("Invalid SSID accepted")
                prompt.assert_called_once()
                assert local.read_bytes() == station
        print("PASS  Hidden SSID prompt, UTF-8 length and preservation of existing credentials")
        for invalid in (["--channel", "0"], ["--channel", "12"], ["--security", "wpa"]):
            with patch("sys.argv", ["configure.py", "--softap", "IEEE", *invalid]), \
                    contextlib.redirect_stderr(io.StringIO()), patch("getpass.getpass") as prompt:
                try:
                    configure.main()
                except SystemExit as err:
                    assert err.code == 2
                else:
                    raise AssertionError("Invalid SoftAP configuration accepted")
                prompt.assert_not_called()
        print("PASS  Separate private SoftAP credentials, default channel and configuration limits")
        archive = Path(tmp) / "bad-release.tar.gz"
        archive.write_bytes(b"not the pinned source archive")
        with patch.object(prepare_wpa, "CACHE", Path(tmp)), \
                patch.dict("os.environ", {"CEDARMAC_WPA_ARCHIVE": str(archive)}):
            try:
                prepare_wpa.prepare()
            except SystemExit as exc:
                assert "SHA-256" in str(exc)
            else:
                raise AssertionError("Unverified source archive accepted")
    print("PASS  PSK derivation, private profile and archive verification")


if __name__ == "__main__":
    main()
