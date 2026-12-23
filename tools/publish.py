"""Incrementally publish local LCDP Packs to a paired Calendar Gift over Wi-Fi."""

import argparse
from dataclasses import dataclass
import hashlib
import http.client
from io import BytesIO
import json
from pathlib import Path
import socket
import ssl
import struct
import time
import uuid
import zlib

from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
KEYS = ROOT / "pack-sync.local"
HOST = "calendar-gift.local"
INDEX_HEADER = struct.Struct("<4I")
ENTRY = struct.Struct("<16sIII32s")
MAX_CHANGE = 64
MAX_BYTES = 8 * 1024 * 1024


@dataclass(frozen=True)
class Pack:
    id: uuid.UUID
    revision: int
    size: int
    header_crc: int
    digest: bytes
    path: Path | None = None

    def descriptor(self):
        return ENTRY.pack(self.id.bytes, self.revision, self.size, self.header_crc, self.digest)


def read_pack(folder, row):
    digest = bytes.fromhex(row["sha256"])
    name = digest[:4].hex().upper() + ".PAK"
    if len(digest) != 32 or row["file"] != name:
        raise ValueError("Filename does not match the Pack digest")
    path = folder / name
    if path.is_symlink() or path.stat().st_size != row["bytes"] or not 1024 < row["bytes"] <= MAX_BYTES:
        raise ValueError(f"Invalid size or file: {path}")
    data = path.read_bytes()
    if hashlib.sha256(data).digest() != digest:
        raise ValueError(f"SHA-256 mismatch: {path}")
    identity = uuid.UUID(row["id"])
    head = struct.unpack_from("<4sHHI16sIii64sI", data)
    stride = {1: 14, 2: 4}.get(head[1])
    if not stride or head[0] != b"LCDP" or head[2:6] != (1024, len(data), identity.bytes, row["revision"]) or not head[5]:
        raise ValueError(f"LCDP header mismatch: {path}")
    if abs(head[6]) > 90000000 or abs(head[7]) > 180000000 or head[9] > 1 or head[8][-1]:
        raise ValueError(f"Invalid location: {path}")
    head[8].split(b"\0")[0].decode("utf-8")
    cursor = 1024
    for i in range(2 * stride):
        offset, size, crc, w, h, x, y, view, reserved = struct.unpack_from("<III6H", data, 108 + i * 24)
        cursor += size
        if offset != cursor - size or reserved or cursor > len(data) or size > 512 * 1024:
            raise ValueError(f"Invalid segment {i} in {name}")
        if i % stride >= 3 and i % 2:
            if not (w and 0 < view <= h and x + w <= 800 and y + view <= 480 and w * h <= 304 * 494):
                raise ValueError(f"Invalid track layout {i} in {name}")
        elif (w, h, x, y, view) != (800, 480, 0, 0, 0):
            raise ValueError(f"Invalid screen dimensions {i} in {name}")
        blob = data[offset:cursor]
        if zlib.crc32(blob) != crc:
            raise ValueError(f"Invalid CRC {i} in {name}")
        with Image.open(BytesIO(blob)) as image:
            if image.format != "JPEG" or image.size != (w, h) or image.info.get("progressive"):
                raise ValueError(f"Invalid JPEG {i} in {name}")
            image.load()
    if cursor != len(data):
        raise ValueError(f"Unexpected trailing bytes: {path}")
    return Pack(identity, head[5], len(data), zlib.crc32(data[:1024]), digest, path)


def selected(folder, positions):
    rows = json.loads((folder / "catalog.json").read_text(encoding="utf-8"))
    if not positions:
        positions = range(1, len(rows) + 1)
    if any(not 1 <= pos <= len(rows) for pos in positions):
        raise ValueError(f"Choose Pack positions from 1 to {len(rows)}")
    packs = [read_pack(folder, rows[pos - 1]) for pos in positions]
    if not packs or len({p.id for p in packs}) != len(packs):
        raise ValueError("Empty selection or duplicate Pack IDs")
    return packs


def parse_records(raw):
    if len(raw) < INDEX_HEADER.size:
        raise ValueError("Missing device catalog")
    magic, generation, count, checksum = INDEX_HEADER.unpack_from(raw)
    if magic != 0x3149434C or not 0 < count <= 4096 or len(raw) != INDEX_HEADER.size + count * ENTRY.size:
        raise ValueError("Incompatible catalog")
    if generation and zlib.crc32(raw[:12] + bytes(4) + raw[16:]) != checksum:
        raise ValueError("Device catalog CRC mismatch")
    records = []
    for key, revision, length, crc, digest in ENTRY.iter_unpack(raw[INDEX_HEADER.size:]):
        records.append(Pack(uuid.UUID(bytes=key), revision, length, crc, digest))
    return generation, records


def parse_index(raw):
    generation, records = parse_records(raw)
    live = {}
    for item in records:
        if item.id in live and live[item.id].revision >= item.revision:
            raise ValueError("Out-of-order device catalog")
        live[item.id] = item
    return generation, live


def changes(packs, live):
    delta = []
    for pack in packs:
        old = live.get(pack.id)
        if old and pack.descriptor() == old.descriptor():
            continue
        if old and pack.revision <= old.revision:
            raise ValueError(f"Conflicting or older revision for {pack.id}. Increment the revision before publishing.")
        delta.append(pack)
    if len(delta) > MAX_CHANGE:
        raise ValueError(f"Select at most {MAX_CHANGE} changed Packs per publication")
    return delta


class CalendarConnection(http.client.HTTPSConnection):
    def __init__(self, host, context):
        super().__init__(host, 8443, context=context, timeout=180)
        self.tls = context

    def connect(self):
        # This firmware advertises only IPv4. Waiting for a missing AAAA answer adds seconds on macOS.
        address = socket.getaddrinfo(self.host, self.port, socket.AF_INET, socket.SOCK_STREAM)[0][4]
        with socket.create_connection(address, timeout=10) as sock:
            self.sock = self.tls.wrap_socket(sock, server_hostname=self.host)
            self.sock.settimeout(self.timeout)


class Publisher:
    def __init__(self, host=HOST, keys=KEYS):
        context = ssl.create_default_context(cafile=str(keys / "pack_ca.pem"))
        context.load_cert_chain(keys / "publisher.pem", keys / "publisher_key.pem")
        self.connection = CalendarConnection(host, context)

    def request(self, method, route="", body=None, headers=None):
        self.connection.request(method, "/v1/packs" + route, body, headers or {})
        response = self.connection.getresponse()
        data = response.read()
        if response.status != 200:
            raise RuntimeError(f"{route}: HTTP {response.status} {data[:160].decode(errors='replace')}")
        return data

    def catalog(self):
        return parse_index(self.request("GET"))

    def publish(self, packs, dry_run=False):
        generation, live = self.catalog()
        delta = changes(packs, live)
        print(f"generation={generation} active={len(live)} changed={len(delta)} skipped={len(packs)-len(delta)}", flush=True)
        for item in delta:
            print(f"{'revise' if item.id in live else 'add'} {item.id} r{item.revision} {item.size:,} bytes")
        if not delta or dry_run:
            return 0
        plan = struct.pack("<I", generation) + b"".join(p.descriptor() for p in delta)
        needed = self.request("POST", "/plan", plan)
        if len(needed) != len(delta) or any(n not in (0, 1) for n in needed):
            raise ValueError("Unexpected upload plan")
        sent = 0
        for i, item in enumerate(delta):
            if not needed[i]:
                print(f"Already staged {item.path.name}", flush=True)
                continue
            start = time.monotonic()
            print(f"Sending {item.path.name} ({item.size:,} bytes)", flush=True)
            with item.path.open("rb") as stream:
                result = self.request("PUT", "/file", stream, {"Content-Length": str(item.size), "X-Pack-Index": str(i)})
            if result != b"verified":
                raise ValueError("Missing Pack verification")
            sent += item.size
            print(f"Verified {item.path.name} in {time.monotonic()-start:.1f}s", flush=True)
        if self.request("POST", "/commit", hashlib.sha256(plan).digest()) != b"active":
            raise ValueError("Activation was not acknowledged")
        version, current = self.catalog()
        expected = {**live, **{p.id: p for p in delta}}
        if (version != generation + 1 or expected.keys() != current.keys() or
                any(current[k].descriptor() != v.descriptor() for k, v in expected.items())):
            raise ValueError("Device catalog does not match the committed release")
        print(f"Confirmed generation={version} active={len(current)}")
        return sent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dir", type=Path, default=ROOT / "build-packs/content")
    parser.add_argument("--only", type=int, nargs="+", help="One-based positions in catalog.json")
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--status", action="store_true")
    args = parser.parse_args()
    client = Publisher()
    try:
        if args.status:
            version, live = client.catalog()
            print(f"generation={version} active={len(live)}")
            for item in live.values():
                print(f"{item.id} r{item.revision} {item.size:,} bytes {item.digest.hex()}")
        else:
            sent = client.publish(selected(args.dir, args.only), args.dry_run)
            print(f"Pack bytes sent: {sent}")
    finally:
        client.connection.close()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, http.client.HTTPException, KeyError) as error:
        raise SystemExit(f"Publication not confirmed: {error}. Check --status before retrying.") from None
