#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline ESPTouch v2 sender checks. No radios or serial ports required."""
from pathlib import Path
import re
import sys
import unittest
from unittest.mock import Mock, patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "tools"))
import esptouch_v2 as sender


class SenderTest(unittest.TestCase):
    ap = (b"cedar.test", bytes.fromhex("02 00 00 00 00 01"))

    def test_android_vector(self):
        # Match the already published Android fixture, including its IV field
        # and the otherwise random alignment bytes in partial blocks.
        source = (HERE / "esptouch_vectors.h").read_text()
        vector = re.search(r"v2_random\[\] = \{([^}]+)\}", source)[1]
        iv = bytes.fromhex("a9 e8 28 df d7 10 40 81 7a a3 1b fa 4b 08 64 ff 58 fd b5 a0")
        with patch.object(sender.secrets, "token_bytes", return_value=iv), \
                patch.object(sender.secrets, "randbelow", side_effect=[17, 73, 107, 44, 76]):
            sizes = sender.encode(*self.ap, b"only-a-test", b"example-test-key", 3, b"sample")
        self.assertEqual(sizes, list(map(int, re.findall(r"\d+", vector))))

    def test_fresh_iv(self):
        key = sender.temporary_key()
        # Complete blocks for both SSID and ciphertext, no random alignment.
        args = (b"sample", self.ap[1], b"P" * 16, key, 0, bytes(48))
        a, b = sender.encode(*args), sender.encode(*args)
        self.assertEqual(a[:12], b[:12])
        self.assertNotEqual(a[15:23], b[15:23])
        self.assertEqual(a[-11:], b[-11:])

    def test_wifi_bytes(self):
        link = b"Connected to 02:00:00:00:00:01 (on test)\n\tSSID: c\\xc3\\xa8dre\n\tfreq: 2437\n"
        with patch.object(sender.socket, "if_nametoindex"), patch.object(sender.subprocess, "run") as run:
            run.return_value.returncode = 0
            run.return_value.stdout = link
            self.assertEqual(sender.wifi_link("test"), ("cèdre".encode(), self.ap[1]))
            run.return_value.stdout = link.replace(b"2437", b"5180")
            with self.assertRaises(RuntimeError):
                sender.wifi_link("test")

    def test_changed_link_stops_before_send(self):
        with patch.object(sender.socket, "socket") as factory, \
                patch.object(sender, "wifi_link", return_value=(b"other", self.ap[1])):
            with self.assertRaisesRegex(RuntimeError, "association changed"):
                sender.send("test", self.ap, b"only-a-test", sender.temporary_key())
            factory.return_value.__enter__.return_value.sendto.assert_not_called()

    def test_wait_for_both_confirmations(self):
        udp, port = Mock(), Mock()
        udp.recv.return_value = bytes([2, 2, 0, 0, 0, 0, 1])
        for order in ((udp, port), (port, udp)):
            udp.reset_mock()
            port.readline.side_effect = [b"Received settings", b"Connected, IPv4 ready, replies sent"]
            with patch.object(sender, "wifi_link", return_value=self.ap), \
                    patch.object(sender.select, "select", side_effect=[([s], [], []) for s in (port, *order)]) as poll:
                sender.exchange(udp, "test", self.ap, [1048, 1085], 2, port, 3)
                self.assertEqual(poll.call_count, 3)
                udp.sendto.assert_called_once_with(bytes(1048), ("255.255.255.255", 7001))

    def test_standalone_receiver(self):
        udp = Mock()
        udp.recv.return_value = bytes([0, 2, 0, 0, 0, 0, 1])
        with patch.object(sender, "wifi_link", return_value=self.ap), \
                patch.object(sender.select, "select", return_value=([udp], [], [])):
            sender.exchange(udp, "test", self.ap, [1048, 1085], 0, None, 3)
            udp.sendto.assert_called_once()


if __name__ == "__main__":
    unittest.main()
