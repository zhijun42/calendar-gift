"""Exercise source identity migration using the real local rendered assets, in a temporary directory."""

import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from tools import build_packs


class IdentityTest(unittest.TestCase):
    def test_reorder_edit_and_return(self):
        root = build_packs.ROOT
        assets = list(build_packs.read_assets((root / "main/calendar_assets.h").read_text()))
        self.assertGreaterEqual(len(assets), 2)
        previous = (root / "build-packs/content/catalog.json").read_bytes()
        with TemporaryDirectory() as folder:
            work = Path(folder)
            cards = work / "cards.json"
            manifest = work / "catalog.json"
            manifest.write_bytes(previous)

            def publish(order):
                cards.write_text(json.dumps([{"morning": {"id": f"place-{i}"}} for i in order]))
                with patch.object(build_packs, "read_assets", return_value=[assets[i] for i in order]):
                    build_packs.build(root / "main", work, cards)
                return json.loads(manifest.read_text())

            initial = publish(range(len(assets)))
            self.assertEqual(initial, json.loads(previous))
            self.assertEqual(publish([1, 0]), [initial[1], initial[0]])
            self.assertEqual(publish([0]), [initial[0]])
            place, images = assets[1]
            assets[1] = ([1, 2, "Edited"] if place != [1, 2, "Edited"] else None, images)
            manifest.unlink()
            revised = publish([1, 0])
            self.assertEqual(revised[1], initial[0])
            self.assertEqual(revised[0]["id"], initial[1]["id"])
            self.assertEqual(revised[0]["revision"], initial[1]["revision"] + 1)
            self.assertNotEqual(revised[0]["sha256"], initial[1]["sha256"])
            with self.assertRaises(ValueError):
                publish([1, 1])
