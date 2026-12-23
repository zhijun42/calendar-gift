"""Integration test on an attached test board. Replaces both photo slots and returns to calendar mode."""

import argparse
import base64
import http.client
import json
from pathlib import Path
import re
import socket
import time
import zlib

import serial

from setup_frame import wait_for


def restart(port, photo=None):
    port.reset_input_buffer()
    port.rts = True
    time.sleep(0.2)
    port.rts = False
    wait_for(port, "rst:", 6)
    if photo is not None:
        crc = f"{zlib.crc32(photo):08x}"
        wait_for(port, rf"Restored slot [12], .+crc={crc}", 8)
        wait_for(port, "screen=photo ", 4)
        print(f"Restored photo {crc} before Wi-Fi", flush=True)
    ip = wait_for(port, r"Ready http://calendar-gift\.local/ IP=([\d.]+)", 30)[1]
    print(f"Board online at {ip}", flush=True)
    return ip


def request(host, expected, body=None):
    client = http.client.HTTPConnection(host, timeout=15)
    try:
        if body is None:
            client.request("GET", "/")
        else:
            client.request("POST", "/v1/photo", body, {"Content-Type": "image/jpeg"})
        response = client.getresponse()
        message = response.read().decode()
        print(response.status, message, flush=True)
        if response.status != expected or (body is None and message != "Calendar Gift / photo frame v1"):
            raise RuntimeError(f"Expected {expected} from the frame")
    finally:
        client.close()


def test_board(port, first, second):
    ip = restart(port)
    request(ip, 200)
    request(ip, 400, b"not a JPEG")
    request(ip, 200, first)
    wait_for(port, "screen=photo ", 4)
    port.write(b"next\nalbum\nstatus\n")
    for _ in range(3):
        wait_for(port, "screen=photo ", 4)
    ip = restart(port, first)

    with socket.create_connection((ip, 80), timeout=5) as connection:
        headers = f"POST /v1/photo HTTP/1.1\r\nHost: {ip}\r\nContent-Type: image/jpeg\r\nContent-Length: {len(second)}\r\n\r\n"
        connection.sendall(headers.encode() + second[:len(second) // 2])
    request(ip, 400, second[:-8])
    ip = restart(port, first)
    port.write(b"calendar\n")
    wait_for(port, "screen=film ", 5)
    ip = restart(port)
    port.write(b"status\n")
    wait_for(port, "screen=film ", 5)
    port.write(b"photo\n")
    wait_for(port, f"crc={zlib.crc32(first):08x}", 5)
    wait_for(port, "screen=photo ", 5)
    port.write(b"calendar\n")
    wait_for(port, "screen=film ", 5)
    request(ip, 200, second)
    restart(port, second)
    port.write(b"calendar\n")
    wait_for(port, "screen=film ", 5)
    print("PASS · Calendar restored", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--replace-photos", action="store_true", required=True, help="Overwrite BOTH stored photos.")
    args = parser.parse_args()
    html = (Path(__file__).resolve().parents[1] / "examples" / "preview.html").read_text()
    films = json.loads(re.search(r'class="desk-content">(.+?)</script>', html)[1])["films"]
    images = [base64.b64decode(films[i]["image"].split(",", 1)[1]) for i in (0, 2)]
    with serial.Serial(port=None, baudrate=115200, timeout=0.3) as port:
        port.port = args.port
        port.dtr = port.rts = False
        port.open()
        test_board(port, *images)


if __name__ == "__main__":
    main()
