"""Create a private, per-calendar TLS trust bundle for the first USB installation."""

from datetime import datetime, timedelta, timezone
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID


DIRECTORY = Path(__file__).resolve().parents[1] / "pack-sync.local"


def make_pair(directory):
    directory.mkdir(mode=0o700, exist_ok=False)
    start = datetime.now(timezone.utc) - timedelta(days=1)
    signing_key = ec.generate_private_key(ec.SECP256R1())
    issuer = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Calendar Gift private CA")])

    def certificate(subject, key):
        return (x509.CertificateBuilder().issuer_name(issuer).subject_name(subject)
                .public_key(key.public_key()).serial_number(x509.random_serial_number())
                .not_valid_before(start).not_valid_after(start + timedelta(days=3653)))

    ca = (certificate(issuer, signing_key)
          .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
          .add_extension(x509.KeyUsage(False, False, False, False, False, True, True, False, False), critical=True)
          .add_extension(x509.SubjectKeyIdentifier.from_public_key(signing_key.public_key()), critical=False)
          .sign(signing_key, hashes.SHA256()))
    pem = serialization.Encoding.PEM
    (directory / "pack_ca.pem").write_bytes(ca.public_bytes(pem))
    for side, common, usage in (("device", "calendar-gift.local", ExtendedKeyUsageOID.SERVER_AUTH),
                                ("publisher", "Calendar Gift Mac", ExtendedKeyUsageOID.CLIENT_AUTH)):
        key = ec.generate_private_key(ec.SECP256R1())
        builder = (certificate(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, common)]), key)
                   .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
                   .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(signing_key.public_key()), critical=False)
                   .add_extension(x509.ExtendedKeyUsage([usage]), critical=False))
        if side == "device":
            builder = builder.add_extension(x509.SubjectAlternativeName([x509.DNSName(common)]), critical=False)
        cert = builder.sign(signing_key, hashes.SHA256())
        (directory / f"{side}.pem").write_bytes(cert.public_bytes(pem))
        path = directory / f"{side}_key.pem"
        path.touch(mode=0o600, exist_ok=False)
        path.write_bytes(key.private_bytes(pem, serialization.PrivateFormat.TraditionalOpenSSL,
                                           serialization.NoEncryption()))


if __name__ == "__main__":
    if DIRECTORY.exists():
        raise SystemExit(f"Pairing directory already exists: {DIRECTORY}. Reuse it for subsequent builds.")
    make_pair(DIRECTORY)
    print(f"Created {DIRECTORY}. Keep the directory private. The CA signing key was not saved.")
