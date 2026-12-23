"""Exercise failed and interrupted transfers on a paired board without committing the selection."""

import argparse
import hashlib
from pathlib import Path
import struct
import time

from tools.publish import Publisher, selected


def interrupted(pack):
    client = Publisher()
    generation, before = client.catalog()
    if pack.id in before:
        raise ValueError("Choose an unpublished Pack for the interruption test")
    body = struct.pack("<I", generation) + pack.descriptor()
    token = hashlib.sha256(body).digest()
    if client.request("POST", "/plan", body) != b"\x01":
        raise ValueError("Already staged")
    try:
        client.request("POST", "/commit", token)
    except RuntimeError as error:
        if "HTTP 409" not in str(error):
            raise
        print("Incomplete commit rejected", flush=True)
    else:
        raise RuntimeError("Device accepted incomplete release")
    client.connection.close()

    payload = pack.path.read_bytes()
    client = Publisher()
    try:
        client.connection.request("PUT", "/v1/packs/file", payload[:65536],
                                  {"Content-Length": str(len(payload)), "X-Pack-Index": "0"})
    finally:
        client.connection.close()
    time.sleep(1)
    client = Publisher()
    if client.catalog() != (generation, before) or client.request("POST", "/plan", body) != b"\x01":
        raise RuntimeError("Incomplete data survived as a valid Pack")
    print("Interrupted at 65536 bytes; original catalog unchanged", flush=True)

    try:
        client.request("PUT", "/file", payload[:256] + bytes(32) + payload[288:], {"X-Pack-Index": "0"})
    except RuntimeError as error:
        if "HTTP 422" not in str(error):
            raise
        print("Corrupt Pack rejected", flush=True)
    else:
        raise RuntimeError("Device accepted invalid bytes")
    client.connection.close()
    client = Publisher()
    if client.catalog() != (generation, before) or client.request("POST", "/plan", body) != b"\x01":
        raise RuntimeError("Bad upload affected current catalog")
    client.connection.close()
    print(f"PASS generation={generation} active={len(before)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dir", type=Path, required=True)
    parser.add_argument("--only", type=int, required=True)
    args = parser.parse_args()
    interrupted(selected(args.dir, [args.only])[0])
