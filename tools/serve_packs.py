"""Let the paired calendar fetch explicitly selected Packs over LAN HTTPS."""

import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
from ipaddress import IPv4Address, IPv4Network
from pathlib import Path
import re
import socket
import ssl
import time

from cryptography.exceptions import InvalidSignature

if __package__:
    from .pair_publisher import make_pair
    from .publish import HOST, KEYS, ROOT, selected
    from .pack_manifest import SignedCatalog, RECEIPT
else:
    from pair_publisher import make_pair
    from publish import HOST, KEYS, ROOT, selected
    from pack_manifest import SignedCatalog, RECEIPT

MAC = ROOT / "pack-mac.local"
PORT = 9443


def lan_address(value):
    ip = IPv4Address(value)
    if not any(ip in IPv4Network(block) for block in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")):
        raise ValueError("Use a private LAN IPv4 address")
    return str(ip)


def route_to(peer):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.connect((peer, 8443))
        return lan_address(sock.getsockname()[0])


def configure(address, directory=MAC, keys=KEYS):
    address = lan_address(address)
    signer = SignedCatalog(keys)
    if not directory.exists():
        make_pair(directory, mac_server=True)
    for name in ("mac_ca", "mac_server", "mac_server_key", "pull_client", "pull_client_key"):
        if not (directory / (name + ".pem")).is_file():
            raise ValueError("Incomplete Mac pairing directory")
    (directory / "mac_config.h").write_text(
        '#pragma once\n#define CLOUD_ORIGIN "https://' + address + ':' + str(PORT) + '"\n'
        'static const unsigned char cloud_target[16] = {' + ",".join(map(str, signer.target)) + '};\n'
    )
    (directory / "address.txt").write_text(address + "\n")
    print(f"Mac endpoint {address}:{PORT} prepared. Keep {directory.name} private.")


def release(packs, directory=MAC, keys=KEYS):
    signer = SignedCatalog(keys)
    catalog = directory / "manifest.bin"
    live = {p.id: p for p in packs}
    if not live or len(live) != len(packs):
        raise ValueError("Select distinct Packs")
    version = 0
    if catalog.exists():
        signed = catalog.read_bytes()
        version, previous = signer.decode(signed)
        # Re-signing unchanged descriptors would produce a second digest at the same generation.
        if list(previous) == list(live) and all(p.descriptor() == previous[p.id].descriptor() for p in packs):
            return version, signed
    signed = signer.encode(version + 1, live)
    temp = directory / "manifest.tmp"
    temp.write_bytes(signed)
    temp.replace(catalog)
    return version + 1, signed


class PackHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, status, body=b"", content_range=None):
        self.send_response(status)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        if content_range:
            self.send_header("Content-Range", content_range)
        if status >= 400 or status == 201:
            self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.headers.get("Transfer-Encoding") or self.headers.get("Content-Length", "0") != "0":
            return self.reply(400)
        if self.path == "/v1/catalog":
            print(f"GET catalog from {self.client_address[0]} release={self.server.version}", flush=True)
            return self.reply(200, self.server.signed)
        pack = self.server.files.get(self.path)
        if pack is None:
            return self.reply(404)
        requested = self.headers.get("Range")
        start = 0
        if requested is not None:
            match = re.fullmatch(r"bytes=([0-9]{1,8})-", requested)
            if not match or int(match[1]) >= pack.size:
                return self.reply(416)
            start = int(match[1])
        data = pack.path.read_bytes()
        if hashlib.sha256(data).digest() != pack.digest:
            return self.reply(409)
        print(f"GET {pack.id} from {self.client_address[0]} offset={start} bytes={len(data)-start}", flush=True)
        span = f"bytes {start}-{len(data)-1}/{len(data)}" if requested else None
        self.reply(206 if requested else 200, data[start:], span)
        self.server.sent += len(data) - start

    def do_PUT(self):
        if self.path != "/v1/receipt":
            return self.reply(404)
        if self.headers.get("Transfer-Encoding") or self.headers.get_all("Content-Length") != [str(RECEIPT.size)]:
            return self.reply(400)
        body = self.rfile.read(RECEIPT.size)
        if len(body) != RECEIPT.size:
            return self.reply(400)
        magic, version, digest, local, count, size = RECEIPT.unpack(body)
        if magic != b"ACK1" or version != self.server.version or digest != hashlib.sha256(self.server.signed).digest():
            return self.reply(409)
        self.reply(201)
        self.server.confirmed = True
        print(f"Device confirmed release={version} local={local} downloaded={count} bytes={size} "
              f"session_bytes={self.server.sent}", flush=True)


class PackServer(HTTPServer):
    def __init__(self, address, peer, packs, directory=MAC, keys=KEYS):
        self.peer = peer
        self.confirmed = False
        self.sent = 0
        self.files = {"/v1/blobs/" + p.digest.hex(): p for p in packs}
        self.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.tls.load_cert_chain(directory / "mac_server.pem", directory / "mac_server_key.pem")
        self.tls.load_verify_locations(directory / "mac_ca.pem")
        self.tls.verify_mode = ssl.CERT_REQUIRED
        super().__init__(address, PackHandler)
        try:
            self.version, self.signed = release(packs, directory, keys)
        except Exception:
            self.server_close()
            raise

    def verify_request(self, request, client_address):
        return client_address[0] == self.peer

    def finish_request(self, request, client_address):
        request.settimeout(20)
        try:
            with self.tls.wrap_socket(request, server_side=True) as secure:
                super().finish_request(secure, client_address)
        except (ConnectionError, ssl.SSLError, TimeoutError) as error:
            print(f"LAN connection closed: {type(error).__name__}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--setup", action="store_true", help="Prepare Mac-only credentials and firmware settings")
    parser.add_argument("--peer", help="Calendar's LAN IPv4 address, defaults to calendar-gift.local")
    parser.add_argument("--dir", type=Path, default=ROOT / "content.local/packages")
    parser.add_argument("--only", type=int, nargs="+", help="One-based positions in catalog.json")
    parser.add_argument("--timeout", type=int, default=300, help="Seconds to wait for a confirmed installation")
    args = parser.parse_args()
    if args.setup == bool(args.only) or args.timeout < 1:
        parser.error("Choose --setup or --only and a positive timeout")
    peer = lan_address(args.peer or socket.gethostbyname(HOST))
    address = route_to(peer)
    if args.setup:
        return configure(address)
    if address != (MAC / "address.txt").read_text().strip():
        raise ValueError("Mac address changed. Rerun --setup and rebuild the Mac pull firmware.")
    packs = selected(args.dir, args.only)
    with PackServer((address, PORT), peer, packs) as server:
        print(f"Ready {address}:{PORT} mTLS peer={peer} release={server.version} packs={len(packs)}", flush=True)
        end = time.monotonic() + args.timeout
        while not server.confirmed:
            server.timeout = max(0, end - time.monotonic())
            if not server.timeout:
                raise SystemExit("No matching device receipt before timeout")
            server.handle_request()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, InvalidSignature) as error:
        raise SystemExit(f"Mac service not confirmed: {error}") from None
