"""Exercise the optional Pack test firmware via UART, without editing the card by default."""

import argparse
import json
from pathlib import Path
import re
import time
import zlib

from PIL import Image
import serial


WORK = Path(__file__).resolve().parents[2] / "build-packs"
PAGES = ("film", "album", "somewhere")


def send(command):
    print(">", command.replace("\n", " / "), flush=True)
    port.write((command + "\n").encode())


def wait(pattern, timeout=8):
    end = time.monotonic() + timeout
    report = time.monotonic() + 4
    last = "no reply"
    while time.monotonic() < end:
        line = port.readline().decode(errors="replace").strip()
        if time.monotonic() > report:
            print("Waiting for", pattern, "after", last, flush=True)
            report += 4
        if not line:
            continue
        if any(token in line for token in ("panic'ed", "abort()", "Backtrace:", "failed to mount", "result=FAIL",
                                           "Pack test requires an idle calendar", "Wait for an idle calendar")):
            raise RuntimeError(line)
        if any(token in line for token in ("desk_calendar:", "pack_sd:", "RGB565 ", "E (")):
            last = line
            print(line, flush=True)
        match = re.search(pattern, line)
        if match:
            return match
    raise TimeoutError(f"Expected {pattern}, last reply {last}")


def info(command=None):
    send((command + "\n" if command else "") + "packinfo")
    m = wait(r"packinfo source=(sd|flash) pack=(\d+) page=(\d+) slot=(\d+) scroll=(\d+) crc=([a-f0-9]+)")
    return m[1], int(m[2]), int(m[3]), int(m[4]), int(m[5]), m[6]


def ready():
    end = time.monotonic() + 6
    while time.monotonic() < end:
        send("status")
        status = wait(r"adjacent=(\d/\d) free_psram=(\d+)")
        if status[1] == "1/1":
            return
        time.sleep(0.18)
    raise TimeoutError("Adjacent pages did not load")


def verify_files(install):
    command = "packinstall" if install else "packcheck"
    send(command)
    for n, item in enumerate(catalog, 1):
        m = wait(r"pack=(\d+) name=(\w+\.PAK) sha256=(\w+)", timeout=60)
        if (int(m[1]), m[2], m[3]) != (n, item["file"], "match"):
            raise ValueError(m[0])
    wait(command + " result=OK")
    ready()


def capture(expected, name):
    ready()
    send("packframe")
    m = wait(r"RGB565 (\d+) ([a-f0-9]+)")
    try:
        port.baudrate = 921600
        port.timeout = 15
        pixels = port.read(int(m[1]))
    finally:
        port.baudrate = 115200
        port.timeout = 0.25
    checksum = f"{zlib.crc32(pixels):08x}"
    if len(pixels) != 800 * 480 * 2 or checksum != m[2] or checksum != expected:
        raise ValueError(f"Invalid capture {name}: {len(pixels)} bytes {checksum} vs {m[2]} vs {expected}")
    image = Image.frombytes("RGB", (800, 480), pixels, "raw", "BGR;16")
    out = WORK / "frames"
    out.mkdir(exist_ok=True)
    image.save(out / f"{name}.png")
    print("Captured", name, checksum)


def inspect_set(screenshots):
    initial = info()
    if initial[0] != "sd":
        raise RuntimeError("No SD Pack on the current screen")
    if initial[3] % 2:
        info("previous")
    for period in ("am", "pm"):
        for page, command in enumerate(("film", "packtap", "packtap")):
            state = info(command)
            if state[0] != "sd" or state[1] != initial[1] or state[2] != page or state[3] % 2 != (period == "pm"):
                raise RuntimeError(f"Wrong page {state}")
            if screenshots:
                capture(state[5], f"{period}-{PAGES[page]}")
            if page == 1:
                scrolled = info("packscroll")
                if scrolled[:4] != state[:4] or scrolled[4] != 80 or scrolled[5] == state[5]:
                    raise RuntimeError("Track scroll failed")
                if info("packscroll") != state:
                    raise RuntimeError("Album did not return to the exact same pixels")
        if period == "am":
            info("next")
    if initial[3] % 2 == 0:
        info("previous")
    info("film")


def compare():
    first = info("packsd")
    count = 0
    for i in range(2 * len(catalog)):
        expected = (first[1] - 1 + (first[3] % 2 + i) // 2) % len(catalog) + 1
        for page, command in enumerate(PAGES):
            sd = info(command)
            if sd[:5] != ("sd", expected, page, first[3] + i, 0):
                raise RuntimeError(f"Expected SD {command}, got {sd}")
            flash = info("packflash")
            if flash[0] != "flash" or flash[2:] != sd[2:]:
                raise RuntimeError(f"Pixel mismatch {sd} vs {flash}")
            if info("packsd") != sd:
                raise RuntimeError(f"SD reread mismatch {sd}")
            count += 1
        if i + 1 < 2 * len(catalog):
            info("next")
    print(f"MATCH {count} SD and Flash frames, including repeat reads")


def gestures():
    for page, name in enumerate(PAGES):
        first = info(name)
        if first[0] != "sd" or first[2] != page:
            raise RuntimeError(first)
        for cmd, step in (("dragtest", 0), ("dragtest next", 1), ("dragtest previous", 0)):
            ready()
            send(cmd)
            m = wait(r"drag duration_us=(\d+) scans=(\d+) updates=(\d+) late=(\d+) end=(-?\d+)")
            if int(m[3]) < 2 or int(m[4]) != 0:
                raise RuntimeError(m[0])
            time.sleep(0.36)
            ready()
            now = info()
            if now[0] != "sd" or now[2] != page or now[3] != first[3] + step or (step == 0 and now != first):
                raise RuntimeError(f"{cmd} ended at {now}")
    info("film")
    print("PASS 9 drags")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--wait-online", action="store_true", help="Wait for the Wi-Fi startup message")
    parser.add_argument("mode", choices=["install", "verify", "compare", "gestures", "pages", "capture"])
    args = parser.parse_args()
    catalog = json.loads((WORK / "content/catalog.json").read_text())
    with serial.Serial(port=None, baudrate=115200, timeout=0.25, exclusive=True, write_timeout=2) as port:
        port.port = args.port
        port.dtr = port.rts = False
        port.open()
        time.sleep(2.8)
        if args.mode == "capture" or args.wait_online:
            # Wi-Fi association logs share the UART and would corrupt the binary frame.
            wait(r"Ready http://calendar-gift\.local/", timeout=45)
        send("status")
        wait(r"screen=(film|album|somewhere) .*touch=ready")
        if args.mode in ("install", "verify"):
            verify_files(args.mode == "install")
        elif args.mode == "compare":
            compare()
        elif args.mode == "gestures":
            gestures()
        else:
            inspect_set(args.mode == "capture")
