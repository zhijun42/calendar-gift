"""Signed Pack manifests shared by the calendar's HTTPS download sources."""

import hashlib
import struct
import uuid

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

if __package__:
    from .publish import KEYS, Pack, ENTRY
else:
    from publish import KEYS, Pack, ENTRY


HEADER = struct.Struct("<4sI16sI")
RECEIPT = struct.Struct("<4sI32sIII")
LIMIT = 4096


class SignedCatalog:
    def __init__(self, keys=KEYS):
        self.target = hashlib.sha256((keys / "pack_ca.pem").read_bytes()).digest()[:16]
        self.public = x509.load_pem_x509_certificate((keys / "publisher.pem").read_bytes()).public_key()
        self.signer = serialization.load_pem_private_key((keys / "publisher_key.pem").read_bytes(), password=None)
        if self.signer.public_key() != self.public:
            raise ValueError("Publisher key does not match the certificate paired with the calendar")

    def encode(self, version, live):
        if not 0 < len(live) <= LIMIT:
            raise ValueError("Invalid catalog size")
        body = HEADER.pack(b"LCP1", version, self.target, len(live)) + b"".join(p.descriptor() for p in live.values())
        return body + self.signer.sign(body, ec.ECDSA(hashes.SHA256()))

    def decode(self, signed):
        if len(signed) < HEADER.size:
            raise ValueError("Truncated catalog")
        magic, version, target, count = HEADER.unpack_from(signed)
        if magic != b"LCP1" or not version or target != self.target or not 0 < count <= LIMIT:
            raise ValueError("Invalid catalog or device")
        n = HEADER.size + count * ENTRY.size
        self.public.verify(signed[n:], signed[:n], ec.ECDSA(hashes.SHA256()))
        live = {}
        for identity, rev, size, crc, digest in ENTRY.iter_unpack(signed[HEADER.size:n]):
            pack = Pack(uuid.UUID(bytes=identity), rev, size, crc, digest)
            if pack.id in live:
                raise ValueError("Duplicate ID")
            live[pack.id] = pack
        return version, live
