"""Package existing LCD7 artwork without recompressing it or regenerating the calendar."""

import argparse
import hashlib
from io import BytesIO
import json
from pathlib import Path
import re
import struct
import uuid
import zlib

from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
HEADER_BYTES = 1024
PREFIX = struct.Struct("<4sHHI16sIii64sI")
IMAGE = struct.Struct("<IIIHHHHHH")
IMAGE_REF = re.compile(r"\{(\d+), (\d+), (\d+), (\d+)\}")


def rows(header, table):
    body = header.split(f" {table}[] = {{", 1)[1].split("};", 1)[0]
    return [line.strip() for line in body.splitlines() if line.strip()]


def refs(line, count):
    found = [tuple(map(int, fields)) for fields in IMAGE_REF.findall(line)]
    if len(found) != count:
        raise ValueError(f"Expected {count} image references in {line}")
    return found


def read_assets(header):
    # This bridge consumes the same generated tables as the already-flashed application.
    films = [refs(row, 1)[0] for row in rows(header, "calendar_films")]
    albums = []
    for row in rows(header, "calendar_albums"):
        plate, tracks = refs(row, 2)
        layout = re.search(r", (\d+), (\d+), (\d+)\},$", row)
        if not layout:
            raise ValueError("Missing album geometry")
        albums.append((plate, (*tracks, *map(int, layout.groups()))))
    slots = [tuple(json.loads(row.rstrip(",").replace("{", "[").replace("}", "]")))
             for row in rows(header, "calendar_lineup")]
    if "calendar_palette_count = 6 " not in header or len(albums) % 6 or not slots:
        raise ValueError("Expected six album backgrounds and a nonempty lineup")
    for index, row in enumerate(rows(header, "somewhere_days")):
        place = None
        if "NULL" not in row:
            match = re.search(r"somewhere_place_t\)\{(.+)\}\},$", row)
            if not match:
                raise ValueError("Invalid Somewhere record")
            place = json.loads("[" + match[1] + "]")
        entries = []
        for period, scene in enumerate(refs(row, 2)):
            film, album = slots[(2 * index + period) % len(slots)]
            entries.extend([films[film], scene])
            for palette in range(6):
                entries.extend(albums[6 * album + palette])
        yield place, entries


def make_pack(data, place, entries, identity, revision):
    if len(entries) != 28:
        raise ValueError("Expected 28 JPEG segments")
    lat, lon, name = place or (0, 0, "")
    label = name.encode("utf-8")
    if len(label) >= 64 or b"\0" in label or not (-90 <= lat <= 90 and -180 <= lon <= 180):
        raise ValueError("Invalid coordinates or label")
    result = bytearray(HEADER_BYTES)
    for i, (offset, length, w, h, *geometry) in enumerate(entries):
        blob = data[offset:offset + length]
        if len(blob) != length or not blob.endswith(b"\xff\xd9"):
            raise ValueError(f"Truncated JPEG {i}")
        with Image.open(BytesIO(blob)) as image:
            if image.format != "JPEG" or image.size != (w, h) or image.info.get("progressive"):
                raise ValueError(f"Invalid JPEG {i}")
            image.load()
        if geometry:
            x, y, view = geometry
            if not (x + w <= 800 and 0 < view <= h and y + view <= 480):
                raise ValueError(f"Invalid track rectangle {i}")
        elif (w, h) != (800, 480):
            raise ValueError(f"Invalid full page {i}")
        IMAGE.pack_into(result, PREFIX.size + i * IMAGE.size, len(result), length, zlib.crc32(blob),
                        w, h, *(geometry or [0, 0, 0]), 0)
        result.extend(blob)
    PREFIX.pack_into(result, 0, b"LCDP", 1, HEADER_BYTES, len(result), identity.bytes, revision,
                     round(lat * 1e6), round(lon * 1e6), label, int(place is not None))
    return result


def build(source, out, cards):
    header = (source / "calendar_assets.h").read_text(encoding="utf-8")
    data = (source / "calendar_assets.bin").read_bytes()
    days = json.loads(cards.read_text(encoding="utf-8"))
    keys = [day.get("pack_key", day["morning"]["id"]) for day in days]
    if not all(isinstance(key, str) and key.strip() for key in keys) or len(keys) != len(set(keys)):
        raise ValueError("Pack source keys must be nonempty and unique")
    # Keep UUIDs next to the source, including retired entries, so rebuilding or reordering cannot reset the pool.
    registry_file = cards.with_name("pack-ids.local.json")
    registry = json.loads(registry_file.read_text(encoding="utf-8")) if registry_file.exists() else {}
    out.mkdir(parents=True, exist_ok=True)
    manifest = out / "catalog.json"
    previous = json.loads(manifest.read_text()) if manifest.exists() else []
    catalog, seeds = [], []
    for index, (key, (place, entries)) in enumerate(zip(keys, read_assets(header), strict=True)):
        old = registry.get(key)
        migrating = not registry_file.exists() and index < len(previous)
        if migrating:
            old = previous[index]
        identity = uuid.UUID(old["id"]) if old else uuid.uuid4()
        revision = old["revision"] if old else 1
        pack = make_pack(data, place, entries, identity, revision)
        if old and hashlib.sha256(pack).hexdigest() != old["sha256"]:
            if migrating:
                raise ValueError("Migrate the original unchanged Pack set before editing its sources")
            revision += 1
            pack = make_pack(data, place, entries, identity, revision)
        digest = hashlib.sha256(pack).hexdigest()
        name = digest[:8].upper() + ".PAK"
        path = out / name
        if path.exists():
            if path.read_bytes() != pack:
                raise ValueError(f"Refusing to replace {path}")
        else:
            with path.open("xb") as f:
                f.write(pack)
        catalog.append(dict(id=str(identity), revision=revision, file=name, bytes=len(pack), sha256=digest))
        registry[key] = dict(id=str(identity), revision=revision, sha256=digest)
        offsets = ",".join(str(entry[0]) for entry in entries)
        prefix = ",".join(map(str, pack[:HEADER_BYTES]))
        digest_bytes = ",".join(map(str, bytes.fromhex(digest)))
        seeds.append(f'    {{"{name}", {{{digest_bytes}}}, {{{offsets}}}, {{{prefix}}}}},')
        print(f"{index + 1}: {name} {len(pack):,} bytes, 28 JPEGs, ID {identity}, revision {revision}")
    if not catalog or len({row["id"] for row in catalog}) != len(catalog):
        raise ValueError("Expected unique Pack IDs")
    temporary = registry_file.with_suffix(".tmp")
    temporary.write_text(json.dumps(registry, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    temporary.replace(registry_file)
    manifest.write_text(json.dumps(catalog, indent=2) + "\n")
    (out / "pack_seeds.h").write_text("static const pack_seed_t seeds[] = {\n" + "\n".join(seeds) + "\n};\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=ROOT / "build-packs" / "content")
    parser.add_argument("--cards", type=Path, default=ROOT / "somewhere.local" / "cards.json",
                        help="The same cards.json used to generate the current calendar assets")
    args = parser.parse_args()
    build(ROOT / "main", args.out, args.cards)
