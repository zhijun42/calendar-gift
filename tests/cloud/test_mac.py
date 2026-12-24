import hashlib
import http.client
from pathlib import Path
import socket
import ssl
import tempfile
import threading
import unittest
import uuid

from tools.pair_publisher import make_pair
from tools.publish import Pack
from tools.serve_packs import PackServer, RECEIPT, configure, lan_address, release


class MacPullTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.keys, self.mac = root / "sync", root / "mac"
        make_pair(self.keys)
        configure("192.168.1.2", self.mac, self.keys)
        data = b"sample" * 8192
        path = root / "sample.PAK"
        path.write_bytes(data)
        self.pack = Pack(uuid.uuid4(), 1, len(data), 0, hashlib.sha256(data).digest(), path)
        self.blob = "/v1/blobs/" + self.pack.digest.hex()
        self.server = PackServer(("127.0.0.1", 0), "127.0.0.1", [self.pack], self.mac, self.keys)
        self.addCleanup(self.server.server_close)
        thread = threading.Thread(target=self.server.serve_forever, args=(0.01,), daemon=True)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(self.server.shutdown)

    def request(self, path, *, body=None, headers=None, paired=True):
        ctx = ssl.create_default_context(cafile=str(self.mac / "mac_ca.pem"))
        if paired:
            ctx.load_cert_chain(self.mac / "pull_client.pem", self.mac / "pull_client_key.pem")
        conn = http.client.HTTPSConnection("calendar-publisher.local", context=ctx, timeout=3)
        with socket.create_connection(self.server.server_address, timeout=3) as sock:
            try:
                conn.sock = ctx.wrap_socket(sock, server_hostname=conn.host)
                conn.request("GET" if body is None else "PUT", path, body, headers or {})
                reply = conn.getresponse()
                return reply.status, reply.read()
            finally:
                conn.close()

    def test_identity_and_scope(self):
        for address in ["0.0.0.0", "127.0.0.1", "8.8.8.8", "::"]:
            with self.assertRaises(ValueError):
                lan_address(address)
        self.assertFalse(self.server.verify_request(None, ("192.168.1.99", 1000)))
        with self.assertRaises((ssl.SSLError, ConnectionResetError, http.client.RemoteDisconnected)):
            self.request("/v1/catalog", paired=False)
        for path in ("/", "/../mac_server_key.pem", "/v1/blobs/" + "0" * 64, "/v1/receipt"):
            self.assertEqual(self.request(path)[0], 404)
        self.assertEqual(self.request(self.blob, body=b"overwrite")[0], 404)

    def test_range_and_changed_file(self):
        data = self.pack.path.read_bytes()
        self.assertEqual(self.request(self.blob), (200, data))
        self.assertEqual(self.request(self.blob, headers={"Range": "bytes=12345-"}), (206, data[12345:]))
        self.assertEqual(self.request(self.blob, headers={"Range": "bytes=99999-"})[0], 416)
        self.pack.path.write_bytes(b"changed")
        self.assertEqual(self.request(self.blob)[0], 409)

    def test_exact_receipt_and_stable_release(self):
        status, signed = self.request("/v1/catalog")
        self.assertEqual(status, 200)
        self.assertEqual(release([self.pack], self.mac, self.keys), (1, signed))
        for version, digest, expected in [(2, hashlib.sha256(signed).digest(), 409), (1, bytes(32), 409),
                                          (1, hashlib.sha256(signed).digest(), 201)]:
            ack = RECEIPT.pack(b"ACK1", version, digest, 2, 1, self.pack.size)
            self.assertEqual(self.request("/v1/receipt", body=ack)[0], expected)
            self.assertEqual(self.server.confirmed, expected == 201)
