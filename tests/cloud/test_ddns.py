from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from tools.pack_ddns import temporary_record
from tools.pair_publisher import make_pair
from tools.serve_packs import configure, publisher_name, select_mac_ipv6


NAME = "lcd7-v6-0123456789abcdef.example.org"
FIRST, SECOND = "2001:4860:4860::8888", "2606:4700:4700::1111"


class FakeDNS:
    def __init__(self):
        self.rows = []
        self.writes = []
        self.fail_after = None

    def request(self, method, path, body=None):
        if method == "GET":
            if path != "?name=" + NAME:
                raise ValueError("Expected exact name lookup")
            return [dict(row) for row in self.rows]
        self.writes.append(method)
        if method == "POST" and path == "":
            self.rows.append(dict(body, id="a" * 32))
        elif path == "/" + "a" * 32 and method == "PATCH":
            self.rows[0].update(body)
        elif path == "/" + "a" * 32 and method == "DELETE":
            return self.rows.pop(0)
        else:
            raise ValueError("Unexpected API mutation")
        if method == self.fail_after:
            raise TimeoutError("lost response")
        return dict(self.rows[0])


class DiscoveryTest(unittest.TestCase):
    def test_publish_change_and_cleanup(self):
        api = FakeDNS()
        with temporary_record(api, NAME) as record:
            self.assertTrue(record.sync(FIRST))
            self.assertFalse(record.sync(FIRST))
            self.assertTrue(record.sync(SECOND))
            self.assertEqual(api.rows[0]["content"], SECOND)
            self.assertFalse(api.rows[0]["proxied"])
            self.assertEqual(api.rows[0]["ttl"], 60)
        self.assertEqual(api.rows, [])
        self.assertEqual(api.writes, ["POST", "PATCH", "DELETE"])

    def test_lost_response_does_not_leave_address(self):
        for method in ("POST", "PATCH"):
            with self.subTest(method=method):
                api = FakeDNS()
                api.fail_after = method
                with self.assertRaises(TimeoutError):
                    with temporary_record(api, NAME) as record:
                        record.sync(FIRST)
                        record.sync(SECOND)
                self.assertEqual(api.rows, [])

    def test_never_replace_or_delete_someone_elses_record(self):
        api = FakeDNS()
        api.rows = [{"name": NAME, "type": "A", "id": "a" * 32}]
        with self.assertRaises(RuntimeError):
            with temporary_record(api, NAME) as record:
                record.sync(FIRST)
        self.assertFalse(api.writes)
        api.rows.clear()
        with patch("tools.pack_ddns.time.sleep"), self.assertRaises(RuntimeError):
            with temporary_record(api, NAME) as record:
                record.sync(FIRST)
                api.rows[0]["comment"] = "someone else"
                record.sync(SECOND)
        self.assertEqual(api.writes, ["POST"])

    def test_mac_selection_and_generated_firmware_input(self):
        with patch("tools.serve_packs.mac_addresses", return_value={FIRST: "temporary", SECOND: "stable"}):
            self.assertEqual(select_mac_ipv6(), SECOND)
            self.assertEqual(select_mac_ipv6(FIRST), FIRST)
            with self.assertRaises(ValueError):
                select_mac_ipv6("::1")
        with tempfile.TemporaryDirectory() as folder:
            keys, mac = Path(folder) / "keys", Path(folder) / "mac"
            make_pair(keys)
            configure(FIRST, mac, keys, ipv6=True)
            previous = (mac / "mac_ipv6.h").read_bytes()
            configure(NAME, mac, keys, dns=True)
            header = (mac / "mac_dns.h").read_text()
            self.assertIn(f'https://{NAME}:9443', header)
            self.assertNotIn(FIRST, header)
            self.assertEqual((mac / "mac_ipv6.h").read_bytes(), previous)

    def test_reject_non_hostname(self):
        for value in ["127.0.0.1", FIRST, "unsafe", "bad..com", "foo.com:9443", "https://example.org",
                      "a." + "z"*64 + ".com", "a.com\n", 'a.com"']:
            with self.assertRaises(ValueError):
                publisher_name(value)
