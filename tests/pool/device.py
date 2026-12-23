"""Verify Pack selection over UART; virtual dates and torn records require the sandbox build."""

import argparse
import json
from pathlib import Path
import re
import time

import serial


ROOT = Path(__file__).resolve().parents[2]
CATALOG = json.loads((ROOT / "build-packs/content/catalog.json").read_text())
IDS = [item["id"].replace("-", "") for item in CATALOG]


def send(command):
    print(">", command, flush=True)
    port.write((command + "\n").encode())


def wait(pattern, timeout=9):
    start = time.monotonic()
    last = "(no data)"
    report = start + 3
    while time.monotonic() - start < timeout:
        line = port.readline().decode(errors="replace").strip()
        if time.monotonic() > report:
            print("waiting for", pattern, "last", last, flush=True)
            report += 3
        if not line:
            continue
        if any(s in line for s in ("panic'ed", "abort()", "Backtrace:", "Guru Meditation", "falling back",
                                   "requires an idle calendar", "History commit failed", "Could not recover history")):
            raise RuntimeError(line)
        if any(s in line for s in ("pack_pool:", "packinfo source=", "pack_sd:", "desk_calendar: screen=")):
            last = line
            print(line, flush=True)
        match = re.search(pattern, line)
        if match:
            return match
    raise TimeoutError(f"{pattern} after {last}")


def boot():
    m = wait(r"restored=(\d+) file=/sd/LCD7P2/(\w+)\.LOG")
    wait(r"LCD7 calendar ready")
    return m[2], int(m[1])


def info(command=""):
    if command:
        send(command)
    send("packinfo")
    m = wait(r"source=(\w+) pack=(\d+) page=(\d+) slot=(\d+) scroll=\d+ crc=(\w+)")
    if m[1] != "sd" or int(m[2]) not in range(1, len(IDS) + 1):
        raise RuntimeError(m[0])
    return int(m[2]), int(m[3]), int(m[4]), m[5]


def history():
    send("history")
    entries = []
    while True:
        m = wait(r"history day=(\d+) id=([a-f0-9]{32}) rev=(\d+) round=(\d+)|count=(\d+) remaining=(\d+) total=(\d+) blocked=(\d+)")
        if m[5]:
            assert len(entries) == int(m[5]) and int(m[7]) == len(set(IDS)) and int(m[8]) == 0
            return entries, int(m[6])
        entries.append((int(m[1]), m[2], int(m[3]), int(m[4])))


def sandbox(name):
    assert re.fullmatch("T[0-9A-F]{1,7}", name), "Refuse to modify real history"
    before, _ = history()
    assert len(before) == 1, "Use a fresh sandbox"
    start, identity, revision, first_round = before[0]
    assert first_round == 1
    original = info()
    assert original[:3] == (IDS.index(identity) + 1, 0, 2 * start)
    for page, command in enumerate(("film", "album", "somewhere")):
        assert info(command)[:3] == (original[0], page, original[2])
    assert info("next")[0] == original[0]
    info("next")
    info("previous")
    assert info("previous")[0] == original[0]
    assert history()[0] == before
    assert info("film") == original
    days = [start + i + (3 if i >= 2 else 0) for i in range(2 * len(IDS) + 1)]
    previous = None
    for i, day in enumerate(days):
        slot = 2 * day
        current = info(f"poolslot {slot}")
        assert current[2] == slot and current[0] != previous
        assert info(f"poolslot {slot+1}")[:3] == (current[0], 0, slot + 1)
        entries, remaining = history()
        group = (i // len(IDS)) + 1
        assert len(entries) == i + 1 and entries[-1] == (day, IDS[current[0]-1], CATALOG[current[0]-1]["revision"], group)
        seen = [entry[1] for entry in entries if entry[3] == group]
        assert len(set(seen)) == len(seen) and remaining == len(IDS) - len(seen)
        if previous:
            assert info("previous") == current
            assert info("previous")[:3] == (previous, 0, days[i - 1] * 2 + 1)
            assert info("next") == current
        previous = current[0]
    assert info(f"poolslot {start*2}") == original
    assert history()[0] == entries
    assert info(f"poolslot {slot}") == current
    send("pooltorn")
    wait("sandbox tail=13")
    port.rts = True
    time.sleep(0.18)
    port.rts = False
    assert boot() == (name, len(entries))
    assert history()[0] == entries and info() == current
    info(f"poolslot {slot + 2}")
    restored, _ = history()
    assert len(restored) == len(entries) + 1 and restored[:-1] == entries
    print(f"PASS {name}: two full rounds, preview, six pages, gaps, clock rollback and torn-tail reset")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--sandbox", action="store_true")
    parser.add_argument("--sync", action="store_true", help="Resolve device Pack numbers from the Wi-Fi catalog")
    args = parser.parse_args()
    if not __debug__:
        raise SystemExit("Run without Python -O")
    with serial.Serial(port=None, baudrate=115200, timeout=0.25, exclusive=True, write_timeout=2) as port:
        port.port = args.port
        port.dtr = port.rts = False
        port.open()
        name, recovered = boot()
        if args.sync:
            from tools.publish import Publisher, parse_records
            wait(r"Ready http://calendar-gift\.local/", timeout=45)
            client = Publisher()
            try:
                version, records = parse_records(client.request("GET"))
            finally:
                client.connection.close()
            CATALOG = [{"id": str(p.id), "revision": p.revision} for p in records]
            IDS = [p.id.hex for p in records]
            print(f"Wi-Fi generation={version} records={len(records)}")
        if args.sandbox:
            sandbox(name)
        else:
            screen = info()
            rows, remaining = history()
            assert len(rows) == recovered
            assert rows[-1][:3] == (screen[2] // 2, IDS[screen[0] - 1], CATALOG[screen[0] - 1]["revision"])
            print(f"PASS {name}: recovered={recovered} remaining={remaining} screen={screen}")
