"""Build firmware/data/cert/x509_crt_bundle.bin from Mozilla's root CAs (curl.se/ca/cacert.pem).

The firmware passes it to WiFiClientSecure::setCACertBundle(), so HTTPS works whatever CA Cloudflare uses.
Format read by esp_crt_bundle.c in the Arduino core: u16 count, then per root (sorted by subject, binary search):
u16 subject length, u16 public key length, subject DER, public key DER. All big-endian.

Usage (from the repo root), about once a year to pick up new roots:
    .venv/bin/pip install cryptography
    curl -sfLo /tmp/cacert.pem https://curl.se/ca/cacert.pem
    .venv/bin/python tools/make_cert_bundle.py /tmp/cacert.pem
"""
import struct
import sys
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import serialization

OUT = Path(__file__).resolve().parent.parent / "firmware/data/cert/x509_crt_bundle.bin"


def build(pem: bytes) -> bytes:
    entries = {}
    for cert in x509.load_pem_x509_certificates(pem):
        name = cert.subject.public_bytes()
        key = cert.public_key().public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)
        entries[name] = key  # same subject twice: keep one, the lookup is by subject only
    out = bytearray(struct.pack(">H", len(entries)))
    for name in sorted(entries):
        out += struct.pack(">HH", len(name), len(entries[name])) + name + entries[name]
    return bytes(out)


def check(bundle: bytes) -> int:
    """Walk the bundle the way the firmware does; returns the number of roots."""
    count, pos, names = struct.unpack_from(">H", bundle)[0], 2, []
    for _ in range(count):
        name_len, key_len = struct.unpack_from(">HH", bundle, pos)
        names.append(bundle[pos + 4:pos + 4 + name_len])
        pos += 4 + name_len + key_len
    assert pos == len(bundle), "trailing bytes"
    assert names == sorted(names), "not sorted"
    return count


if __name__ == "__main__":
    bundle = build(Path(sys.argv[1]).read_bytes())
    count = check(bundle)
    assert count > 100, f"only {count} roots, wrong input?"
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(bundle)
    print(f"{OUT}: {count} roots, {len(bundle)} bytes")
