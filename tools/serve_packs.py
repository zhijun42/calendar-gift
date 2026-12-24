"""Let the paired calendar fetch explicitly selected Packs over LAN HTTPS."""

import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
from ipaddress import IPv4Address, IPv4Network, IPv6Address
from pathlib import Path
import re
import socket
import ssl
import subprocess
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


def global_ipv6(value):
    address = IPv6Address(value)
    if not address.is_global or address.is_multicast or address.ipv4_mapped or address.scope_id:
        raise ValueError("Use a global unicast IPv6 address")
    return str(address)


def publisher_name(value):
    host = value.lower().removesuffix(".")
    labels = host.split(".")
    if (len(host) > 253 or len(labels) < 2 or not labels[-1].isalpha()
            or not all(re.fullmatch(r"[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?", label) for label in labels)):
        raise ValueError("Use a DNS hostname without a scheme, path, address literal or port")
    return host


def mac_addresses():
    route = subprocess.check_output(["/sbin/route", "-n", "get", "-inet6", "default"], text=True)
    match = re.search(r"interface:\s+(en[0-9]+)\s*$", route, re.MULTILINE)
    if not match:
        raise ValueError("No native Mac network interface on the default IPv6 route")
    lines = subprocess.check_output(["/sbin/ifconfig", match[1]], text=True).splitlines()
    addresses = {}
    for line in lines:
        fields = line.split()
        if fields[:1] != ["inet6"] or {"deprecated", "tentative", "duplicated", "detached"}.intersection(fields):
            continue
        try:
            ip = global_ipv6(fields[1])
        except ValueError:
            continue
        addresses[ip] = "temporary" if "temporary" in fields else "stable"
    return addresses


def select_mac_ipv6(bind=None):
    addresses = mac_addresses()
    if bind is not None:
        address = global_ipv6(bind)
        if address not in addresses:
            raise ValueError("Requested IPv6 address is not active on the Mac")
        return address
    stable = [addr for addr, kind in addresses.items() if kind == "stable"]
    if len(stable) != 1:
        raise ValueError("Expected one stable global IPv6 address on the active Mac interface")
    return stable[0]


def configure(address, directory=MAC, keys=KEYS, *, ipv6=False, dns=False):
    if dns:
        address = publisher_name(address)
    else:
        address = global_ipv6(address) if ipv6 else lan_address(address)
    signer = SignedCatalog(keys)
    if not directory.exists():
        make_pair(directory, mac_server=True)
    for name in ("mac_ca", "mac_server", "mac_server_key", "pull_client", "pull_client_key"):
        if not (directory / (name + ".pem")).is_file():
            raise ValueError("Incomplete Mac pairing directory")
    host = f"[{address}]" if ipv6 and not dns else address
    header = "mac_dns.h" if dns else "mac_ipv6.h" if ipv6 else "mac_config.h"
    endpoint = "hostname.txt" if dns else "address6.txt" if ipv6 else "address.txt"
    (directory / header).write_text(
        '#pragma once\n' + (f'#define CALENDAR_MAC_HOST "{host}"\n' if dns else '') +
        '#define CLOUD_ORIGIN "https://' + host + ':' + str(PORT) + '"\n'
        'static const unsigned char cloud_target[16] = {' + ",".join(map(str, signer.target)) + '};\n'
    )
    (directory / endpoint).write_text(address + "\n")
    print(f"Mac endpoint {'DNS' if dns else 'IPv6' if ipv6 else address}:{PORT} prepared. Keep {directory.name} private.")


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
            print(f"GET catalog from {self.server.peer_label} release={self.server.version}", flush=True)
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
        print(f"GET {pack.id} from {self.server.peer_label} offset={start} bytes={len(data)-start}", flush=True)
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
        if magic != self.server.receipt_magic or version != self.server.version or digest != hashlib.sha256(self.server.signed).digest():
            return self.reply(409)
        if magic == b"VFY1" and (count != 1 or size != self.server.test_size or self.server.sent < size):
            return self.reply(409)
        self.reply(201)
        self.server.confirmed = True
        print(f"Device confirmed release={version} local={local} downloaded={count} bytes={size} "
              f"session_bytes={self.server.sent}", flush=True)


class PackServer(HTTPServer):
    receipt_magic = b"ACK1"

    def __init__(self, address, peer, packs, directory=MAC, keys=KEYS):
        self.peer = peer
        self.peer_label = "paired IPv6" if self.address_family == socket.AF_INET6 else peer
        self.confirmed = False
        self.sent = 0
        self.files = {"/v1/blobs/" + p.digest.hex(): p for p in packs}
        self.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.tls.load_cert_chain(directory / "mac_server.pem", directory / "mac_server_key.pem")
        self.tls.load_verify_locations(directory / "mac_ca.pem")
        self.tls.verify_mode = ssl.CERT_REQUIRED
        super().__init__(address, PackHandler)
        try:
            self.version, self.signed = self.catalog(packs, directory, keys)
        except Exception:
            self.server_close()
            raise

    def catalog(self, packs, directory, keys):
        return release(packs, directory, keys)

    def verify_request(self, request, client_address):
        return client_address[0] == self.peer

    def finish_request(self, request, client_address):
        request.settimeout(20)
        try:
            with self.tls.wrap_socket(request, server_side=True) as secure:
                super().finish_request(secure, client_address)
        except (ConnectionError, ssl.SSLError, TimeoutError) as error:
            print(f"LAN connection closed: {type(error).__name__}", flush=True)


class IPv6VerificationServer(PackServer):
    address_family = socket.AF_INET6
    receipt_magic = b"VFY1"

    def server_bind(self):
        self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
        super().server_bind()

    def catalog(self, packs, directory, keys):
        signed = (directory / "manifest.bin").read_bytes()
        version, previous = SignedCatalog(keys).decode(signed)
        if (len(packs) != 1 or list(previous) != [packs[0].id] or
                previous[packs[0].id].descriptor() != packs[0].descriptor()):
            raise ValueError("IPv6 verification requires the last installed single-Pack Mac release")
        self.test_size = packs[0].size
        return version, signed

    def verify_request(self, request, client_address):
        return IPv6Address(client_address[0]) == IPv6Address(self.peer)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--setup", action="store_true", help="Prepare Mac-only credentials and firmware settings")
    parser.add_argument("--peer", help="Calendar address, required in IPv6 verification mode")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify-ipv6", metavar="MAC_IPV6", help="Verify the previous release over IPv6 without installing")
    mode.add_argument("--verify-host", metavar="HOSTNAME", help="Verify over IPv6 using a stable DNS name")
    parser.add_argument("--dir", type=Path, default=ROOT / "content.local/packages")
    parser.add_argument("--only", type=int, nargs="+", help="One-based positions in catalog.json")
    parser.add_argument("--timeout", type=int, default=300, help="Seconds to wait for a confirmed installation")
    args = parser.parse_args()
    if args.setup == bool(args.only) or args.timeout < 1:
        parser.error("Choose --setup or --only and a positive timeout")
    if args.verify_host:
        host = publisher_name(args.verify_host)
        if args.setup:
            return configure(host, dns=True)
        if not args.peer or (MAC / "hostname.txt").read_text().strip() != host:
            parser.error("Use the configured hostname and specify --peer")
        address, peer = select_mac_ipv6(), global_ipv6(args.peer)
        server_type = IPv6VerificationServer
    elif args.verify_ipv6:
        if not args.setup and not args.peer:
            parser.error("IPv6 verification requires --peer")
        address = global_ipv6(args.verify_ipv6)
        peer = global_ipv6(args.peer) if args.peer else None
        server_type, address_file = IPv6VerificationServer, "address6.txt"
    else:
        peer = lan_address(args.peer or socket.gethostbyname(HOST))
        address = route_to(peer)
        server_type, address_file = PackServer, "address.txt"
    if args.setup:
        return configure(address, ipv6=bool(args.verify_ipv6))
    if not args.verify_host and address != (MAC / address_file).read_text().strip():
        raise ValueError("Mac address changed. Rerun --setup and rebuild the Mac pull firmware.")
    packs = selected(args.dir, args.only)
    with server_type((address, PORT), peer, packs) as server:
        print(f"Ready {'IPv6' if args.verify_ipv6 or args.verify_host else address}:{PORT} mTLS peer={server.peer_label} "
              f"release={server.version} packs={len(packs)}", flush=True)
        end = time.monotonic() + args.timeout
        while not server.confirmed:
            server.timeout = max(0, end - time.monotonic())
            if not server.timeout:
                raise SystemExit("No matching device receipt before timeout")
            server.handle_request()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, InvalidSignature, subprocess.CalledProcessError) as error:
        raise SystemExit(f"Mac service not confirmed: {error}") from None
