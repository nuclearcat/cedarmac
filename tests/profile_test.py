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
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples/ipv4_relay"))
import configure
import prepare_wpa
import provision


def saved_profiles(local, original):
    output = io.StringIO()

    def run(*args, prompts=(), rejected=False):
        before = local.read_bytes()
        with patch.object(configure, "LOCAL", local), patch("sys.argv", ["configure.py", *args]), \
                patch("getpass.getpass", side_effect=prompts) as prompt, \
                contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            try:
                configure.main()
                assert not rejected
            except SystemExit as err:
                assert rejected and err.code == 2 and local.read_bytes() == before
            assert prompt.call_count == len(prompts)
        assert stat.S_IMODE(local.stat().st_mode) == 0o600

    run("--append", "--channel", "13", prompts=("café", "test-string"))
    run("--append", "--security", "wpa", prompts=("legacy", "old-string"))
    run("--append", prompts=("z" * 32, "shared-test"))
    entries = configure.read_station(local)
    assert [item.ssid.decode() for item in entries] == ["IEEE", "café", "legacy", "z" * 32]
    assert entries[1].channel == 13 and entries[2].security == "WPA"
    assert entries[1].pmk == configure.derive_key("café".encode(), "test-string")
    run("--append", rejected=True)
    run("--remove", "3")
    run("--append", prompts=("café",), rejected=True)
    run("--softap", "--append", rejected=True)
    run("--remove", "4", rejected=True)
    run("--remove", "1", "--channel", "6", rejected=True)
    run(prompts=("replacement", "new-string"))
    assert configure.read_station(local)[1:] == [entries[1], entries[3]]
    run("--remove", "1")
    assert configure.read_station(local)[0] == entries[1]
    run("--remove", "2")
    run("--remove", "1", rejected=True)
    run(prompts=("IEEE", "password"))
    assert local.read_bytes() == original
    for secret in ("IEEE", "café", "test-string", "legacy", "shared-test", "new-string"):
        assert secret not in output.getvalue()
    with patch("os.replace", side_effect=OSError):
        try:
            configure.save(local, "incomplete")
        except OSError:
            pass
        else:
            raise AssertionError("Failed replacement was ignored")
    assert local.read_bytes() == original and not list(local.parent.glob("wifi.local.h.*"))
    local.write_bytes(original + b"unexpected")
    run("--append", rejected=True)
    local.write_bytes(original)
    print("PASS  Saved network order, UTF-8, limits, duplicate rejection and atomic private updates")


def virtual_profiles(local, ap):
    dual = local.with_name("dual-softap.local.h")
    before = local.read_bytes(), ap.read_bytes()
    output = io.StringIO()
    with patch.object(configure, "LOCAL", local), patch.object(configure, "AP_LOCAL", ap), \
            patch.object(configure, "DUAL_LOCAL", dual), \
            patch("sys.argv", ["configure.py", "--dual-softap", "--channel", "11"]), \
            contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
        with patch("getpass.getpass", side_effect=["primary", "password", "café", "guest-key"]):
            configure.main()
        original = dual.read_text()
        assert stat.S_IMODE(dual.stat().st_mode) == 0o600
        assert "SOFTAP_CHANNEL 11" in original
        assert r'SECOND_SSID "\x63\x61\x66\xc3\xa9"' in original
        for label, name, password in (("PRIMARY", "primary", "password"), ("SECOND", "café", "guest-key")):
            key = configure.derive_key(name.encode(), password).hex()
            assert f'{label}_PSK "{key}"' in original and key not in output.getvalue()
            assert password not in original and name not in output.getvalue() and password not in output.getvalue()
        for prompts in (["test", "test-123", "test"], ["test", "test-123", "new", "short"]):
            with patch("getpass.getpass", side_effect=prompts):
                try:
                    configure.main()
                except SystemExit as err:
                    assert err.code == 2
                else:
                    raise AssertionError("Invalid second AP accepted")
                assert dual.read_text() == original
    assert (local.read_bytes(), ap.read_bytes()) == before
    print("PASS  Two separate SoftAP profiles, hidden prompts and atomic replacement")


def relay_profiles(directory):
    path = directory / "relay.local.h"
    output = io.StringIO()
    prompts = ["upstream", "first-test-key", "downstream", "other-test-key"]
    args = ["provision.py", "--save", "--channel", "6", "--discovery-port", "50123"]
    with patch.object(provision, "HERE", directory), patch("sys.argv", args), \
            patch("getpass.getpass", side_effect=prompts), contextlib.redirect_stdout(output):
        provision.main()
    upstream, ap = (prompts[0].encode(), prompts[1]), (prompts[2].encode(), prompts[3])
    wire = provision.profile(6, 50123, upstream, ap)
    assert bytes.fromhex(wire) == (bytes([6, 195, 203, 8, 10]) + upstream[0] + ap[0] +
                                  configure.derive_key(*upstream) + configure.derive_key(*ap))
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    assert wire in path.read_text() and wire not in output.getvalue()
    assert all(text not in path.read_text() + output.getvalue() for text in prompts)
    for port, other in [(67, ap), (68, ap), (65536, ap), (0, (upstream[0], ap[1])),
                        (0, (ap[0], upstream[1])), (0, (b"x" * 33, ap[1]))]:
        try:
            provision.profile(6, port, upstream, other)
        except ValueError:
            continue
        raise AssertionError("Invalid relay profile accepted")
    print("PASS  Relay profiles, private output and USB wire format")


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
        saved_profiles(local, station)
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
        virtual_profiles(local, ap)
        relay_profiles(Path(tmp))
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
