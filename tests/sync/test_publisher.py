from dataclasses import replace
import hashlib
from pathlib import Path
import struct
import tempfile
import unittest
import uuid
import zlib

from tools.publish import INDEX_HEADER, Pack, Publisher, changes, parse_index


class LocalPublisher(Publisher):
    def __init__(self, installed, accepted, staged):
        self.installed = installed
        self.accepted = accepted
        self.staged = staged
        self.generation = 5
        self.sent = []

    def catalog(self):
        return self.generation, self.installed

    def request(self, method, route="", body=None, headers=None):
        plan = struct.pack("<I", 5) + b"".join(p.descriptor() for p in self.accepted)
        if route == "/plan" and body == plan:
            return bytes(int(p.id not in self.staged) for p in self.accepted)
        if route == "/file" and method == "PUT":
            item = self.accepted[int(headers["X-Pack-Index"])]
            if hashlib.sha256(body.read()).digest() != item.digest:
                raise ValueError("Sent incorrect bytes")
            self.sent.append(item.id)
            return b"verified"
        if route == "/commit" and body == hashlib.sha256(plan).digest():
            self.installed = {**self.installed, **{p.id: p for p in self.accepted}}
            self.generation += 1
            return b"active"
        raise AssertionError(route)


class PublishTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.packs = []
        for i in range(4):
            path = Path(directory.name) / f"{i}.PAK"
            content = bytes([i]) * 4096
            path.write_bytes(content)
            self.packs.append(Pack(uuid.uuid4(), 1, len(content), 0, hashlib.sha256(content).digest(), path))

    def test_resume_revision_and_addition(self):
        a, b, c, d = self.packs
        updated = replace(d, id=a.id, revision=2)
        client = LocalPublisher({a.id: a, b.id: b}, [updated, c], {c.id})
        self.assertEqual(client.publish([updated, c], dry_run=True), 0)
        self.assertEqual(client.generation, 5)
        self.assertEqual(client.publish([updated, c]), updated.size)
        self.assertEqual(client.sent, [a.id])
        self.assertEqual(client.installed, {a.id: updated, b.id: b, c.id: c})
        self.assertEqual(client.publish([updated, c]), 0)
        self.assertEqual(client.generation, 6)

    def test_revision_conflicts(self):
        old, newer = self.packs[:2]
        for conflict in (replace(newer, id=old.id), replace(old, revision=0)):
            with self.assertRaises(ValueError):
                changes([conflict], {old.id: old})

    def test_device_index(self):
        a, b = self.packs[:2]
        revised = replace(b, id=a.id, revision=2)
        header = INDEX_HEADER.pack(0x3149434C, 4, 2, 0)
        rows = a.descriptor() + revised.descriptor()
        valid = header[:12] + struct.pack("<I", zlib.crc32(header + rows)) + rows
        generation, records = parse_index(valid)
        self.assertEqual(generation, 4)
        self.assertEqual(records[a.id].descriptor(), revised.descriptor())
        self.assertEqual(len(records), 1)
        for bad in (valid[:-1], valid + b"\0", valid[:30] + bytes([valid[30] ^ 1]) + valid[31:]):
            with self.assertRaises(ValueError):
                parse_index(bad)
