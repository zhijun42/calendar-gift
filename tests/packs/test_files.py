"""Check the Pack artifacts independently of the ESP32 and the packaging code."""

import hashlib
from io import BytesIO
import json
from pathlib import Path
import struct
import unittest
import uuid
import zlib

from PIL import Image


class PackFiles(unittest.TestCase):
    def test_catalog(self):
        directory = Path(__file__).resolve().parents[2] / "build-packs/content"
        catalog = json.loads((directory / "catalog.json").read_text())
        self.assertTrue(catalog)
        self.assertEqual(len({item["id"] for item in catalog}), len(catalog))
        for item in catalog:
            with self.subTest(file=item["file"]):
                data = (directory / item["file"]).read_bytes()
                self.assertEqual(len(data), item["bytes"])
                self.assertEqual(hashlib.sha256(data).hexdigest(), item["sha256"])
                head = struct.unpack_from("<4sHHI16sIii64sI", data)
                self.assertEqual(head[:6], (b"LCDP", 1, 1024, len(data), uuid.UUID(item["id"]).bytes, item["revision"]))
                self.assertIn(head[9], (0, 1))
                self.assertLessEqual(abs(head[6]), 90000000)
                self.assertLessEqual(abs(head[7]), 180000000)
                self.assertTrue(head[8].endswith(b"\0"))
                head[8].rstrip(b"\0").decode("utf-8")
                cursor = head[2]
                for i in range(28):
                    offset, size, crc, w, h, x, y, view, reserved = struct.unpack_from("<III6H", data, 108 + i * 24)
                    self.assertEqual(offset, cursor)
                    cursor += size
                    self.assertLessEqual(cursor, len(data))
                    jpeg = data[offset:cursor]
                    self.assertEqual(zlib.crc32(jpeg), crc)
                    with Image.open(BytesIO(jpeg)) as img:
                        img.load()
                        self.assertEqual(img.format, "JPEG")
                        self.assertEqual(img.size, (w, h))
                        self.assertFalse(img.info.get("progressive"))
                    if i % 14 >= 3 and i % 2:
                        self.assertTrue(0 < view <= h and x + w <= 800 and y + view <= 480)
                    else:
                        self.assertEqual((w, h, view), (800, 480, 0))
                    self.assertEqual(reserved, 0)
                self.assertEqual(cursor, len(data))
