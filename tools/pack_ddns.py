"""Temporarily advertise a directly reachable Mac. DNS only, no HTTP proxy or storage."""

import argparse
from contextlib import contextmanager
import hashlib
from ipaddress import IPv6Address
import json
import os
import re
import secrets
import signal
import time
import urllib.error
import urllib.parse
import urllib.request

if __package__:
    from .serve_packs import MAC, global_ipv6, publisher_name, select_mac_ipv6
else:
    from serve_packs import MAC, global_ipv6, publisher_name, select_mac_ipv6


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args):
        raise ValueError("Unexpected redirect while updating DNS")


def fingerprint(address):
    return hashlib.sha256(IPv6Address(address).packed).hexdigest()[:8]


class CloudflareDNS:
    def __init__(self, zone_id, token):
        if not re.fullmatch("[a-f0-9]{32}", zone_id) or not token:
            raise ValueError("Supply the zone ID and a scoped DNS token")
        self.base = f"https://api.cloudflare.com/client/v4/zones/{zone_id}/dns_records"
        self.token = token
        self.opener = urllib.request.build_opener(NoRedirect)

    def request(self, method, suffix, body=None):
        req = urllib.request.Request(self.base + suffix, method=method,
                                     data=json.dumps(body).encode() if body is not None else None)
        req.add_unredirected_header("Authorization", "Bearer " + self.token)
        req.add_header("Content-Type", "application/json")
        req.add_header("User-Agent", "CalendarGiftDNS/1.0")
        try:
            with self.opener.open(req, timeout=15) as response:
                data = json.load(response)
        except urllib.error.HTTPError as error:
            raise RuntimeError(f"Cloudflare DNS {method} failed with HTTP {error.code}") from None
        if not data.get("success"):
            raise RuntimeError("DNS operation not confirmed")
        return data["result"]


class TemporaryAAAA:
    def __init__(self, api, hostname):
        self.api = api
        self.name = publisher_name(hostname)
        if not re.fullmatch(r"lcd7-v6-[0-9a-f]{16}\..+", self.name):
            raise ValueError("Only a dedicated, randomly named lcd7-v6 test record is supported")
        self.marker = "calendar-test-" + secrets.token_hex(16)
        self.record_id = None
        self.started = False

    def records(self):
        return self.api.request("GET", "?" + urllib.parse.urlencode({"name": self.name}))

    def owned(self, records):
        own = [r for r in records if r.get("name") == self.name and r.get("type") == "AAAA"
               and r.get("comment") == self.marker and not r.get("proxied", True)
               and (self.record_id is None or r.get("id") == self.record_id)]
        if len(own) != 1 or not re.fullmatch("[a-f0-9]{32}", own[0].get("id", "")):
            raise RuntimeError("DNS record ownership changed; refusing to modify it")
        return own[0]

    def sync(self, address):
        value = global_ipv6(address)
        records = self.records()
        payload = dict(type="AAAA", name=self.name, ttl=60, proxied=False, content=value, comment=self.marker)
        if not self.started:
            if records:
                raise RuntimeError("Test hostname already in use")
            # Read back by marker during cleanup even if the create response is lost.
            self.started = True
            record = self.owned([self.api.request("POST", "", payload)])
            self.record_id = record["id"]
        else:
            record = self.owned(records)
            if len(records) != 1:
                raise RuntimeError("Unexpected records at the test name")
            if global_ipv6(record["content"]) == value:
                return False
            self.api.request("PATCH", "/" + record["id"], {"content": value})
        record = self.owned(self.records())
        if global_ipv6(record["content"]) != value or record["ttl"] != 60:
            raise RuntimeError("DNS readback mismatch")
        print(f"AAAA confirmed, TTL=60 fingerprint={fingerprint(value)}", flush=True)
        return True

    def close(self):
        if not self.started:
            return
        for attempt in range(1, 5):
            try:
                records = self.records()
                if records:
                    record = self.owned(records)
                    self.api.request("DELETE", "/" + record["id"])
                if not self.records():
                    self.started = False
                    print("Temporary DNS name absent, cleanup verified", flush=True)
                    return
                raise RuntimeError("DNS name still in use")
            except (OSError, RuntimeError) as error:
                print(f"Cleanup check {attempt}/4: {error}", flush=True)
                if attempt == 4:
                    raise
                time.sleep(attempt * 2)


@contextmanager
def temporary_record(api, hostname):
    record = TemporaryAAAA(api, hostname)
    try:
        yield record
    finally:
        record.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zone-id", required=True)
    parser.add_argument("--seconds", type=int, default=600)
    args = parser.parse_args()
    if not 1 <= args.seconds <= 1800:
        parser.error("Choose a test duration between 1 and 1800 seconds")
    name = (MAC / "hostname.txt").read_text().strip()
    api = CloudflareDNS(args.zone_id, os.environ.get("CLOUDFLARE_DNS_API_TOKEN"))
    deadline = time.monotonic() + args.seconds

    def stop(*_):
        nonlocal deadline
        deadline = 0

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    with temporary_record(api, name) as record:
        last = None
        while time.monotonic() < deadline:
            try:
                address = select_mac_ipv6()
                if address != last:
                    record.sync(address)
                    last = address
                print(f"Monitoring active Mac IPv6 fingerprint={fingerprint(address)}", flush=True)
            except (ValueError, OSError) as error:
                print(f"Waiting for a usable network: {type(error).__name__}", flush=True)
            time.sleep(max(0, min(5, deadline - time.monotonic())))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, RuntimeError) as error:
        raise SystemExit(str(error)) from None
