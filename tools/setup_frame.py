"""Provision a Calendar Gift board through its USB serial console."""

import argparse
from getpass import getpass
import re
import subprocess
import time

import serial


def wait_for(port, pattern, timeout, probe=False):
    end = time.monotonic() + timeout
    last_probe = 0
    while time.monotonic() < end:
        if probe and time.monotonic() - last_probe > 1:
            port.write(b"\nstatus\n")
            last_probe = time.monotonic()
        line = port.readline().decode(errors="replace")
        match = re.search(pattern, line)
        if match:
            return match
        if "Wi-Fi setup failed" in line:
            raise SystemExit("Device rejected Wi-Fi setup.")
        if "Wi-Fi disconnected" in line:
            print(line.strip(), flush=True)
    raise SystemExit("Timed out waiting for the frame. Check the USB port, Wi-Fi band and credentials.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--ssid", required=True)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--keychain", action="store_true", help="Read the named Wi-Fi entry from macOS Keychain.")
    source.add_argument("--dialog", action="store_true", help="Use a local masked password dialog.")
    args = parser.parse_args()
    ssid = args.ssid.encode()
    if args.dialog:
        import tkinter as tk
        from tkinter import simpledialog

        root = tk.Tk()
        root.withdraw()
        root.attributes("-topmost", True)
        value = simpledialog.askstring(
            "Calendar Gift · 相框配网", f"请输入 Wi-Fi「{args.ssid}」的密码。\n仅通过 USB 发送到相框，不写入电脑文件。",
            show="●", parent=root,
        )
        root.destroy()
        if value is None:
            raise SystemExit("Setup cancelled.")
        password = value.encode()
    elif args.keychain:
        try:
            password = subprocess.check_output(
                ["security", "find-generic-password", "-D", "AirPort network password", "-a", args.ssid, "-w"]
            ).removesuffix(b"\n")
        except subprocess.CalledProcessError:
            raise SystemExit("Keychain entry unavailable. Retry without --keychain.") from None
    else:
        password = getpass("Wi-Fi password: ").encode()
    if not 1 <= len(ssid) <= 32 or not 8 <= len(password) <= 63:
        raise SystemExit("Expected a 1–32 byte SSID and an 8–63 byte Wi-Fi passphrase.")
    with serial.Serial(port=None, baudrate=115200, timeout=0.3) as port:
        port.port = args.port
        port.dtr = port.rts = False
        port.open()
        wait_for(port, r"desk_calendar: screen=(film|album|somewhere|photo) ", 12, probe=True)
        port.write(f"wifi {ssid.hex()} {password.hex()}\n".encode())
        wait_for(port, "Wi-Fi configuration saved", 22)
        print("Configuration verified and saved.", flush=True)
        match = wait_for(port, r"Ready http://calendar-gift\.local/ IP=([\d.]+)", 40)
        print(f"Frame online at http://calendar-gift.local/ or http://{match[1]}/")


if __name__ == "__main__":
    main()
