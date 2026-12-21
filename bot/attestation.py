"""Android Keystore key attestation for Insomniac result files.

Checks a certificate chain exported by the app (docs/RESULT_FORMAT.md): every
certificate is signed by the next one, the last one carries a pinned Google
hardware attestation root key, and the leaf's KeyDescription extension
(OID 1.3.6.1.4.1.11129.2.1.17) says the key was made in secure hardware for
our package, signed with an allowed signing certificate, with the payload hash
as challenge. Works offline; no Google service is contacted.
"""
from __future__ import annotations

import base64
import hashlib
from dataclasses import dataclass, field
from pathlib import Path

from cryptography import x509
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

KEY_DESCRIPTION_OID = x509.ObjectIdentifier("1.3.6.1.4.1.11129.2.1.17")
PACKAGE = "dev.nightshot.throughputbench"
SECURITY_LEVELS = {0: "software", 1: "tee", 2: "strongbox"}
BOOT_STATES = {0: "verified", 1: "self-signed", 2: "unverified", 3: "failed"}


class AttestationError(Exception):
    pass


# ---------------------------------------------------------------- DER

@dataclass
class Tlv:
    cls: int          # 0 universal, 1 application, 2 context, 3 private
    constructed: bool
    tag: int
    value: bytes


def der_items(data: bytes) -> list[Tlv]:
    """All TLVs at one nesting level."""
    items, i = [], 0
    while i < len(data):
        first = data[i]
        i += 1
        cls, constructed, tag = first >> 6, bool(first & 0x20), first & 0x1F
        if tag == 0x1F:  # high tag number, base 128
            tag = 0
            while True:
                b = data[i]
                i += 1
                tag = (tag << 7) | (b & 0x7F)
                if not b & 0x80:
                    break
        length = data[i]
        i += 1
        if length & 0x80:
            n = length & 0x7F
            length = int.from_bytes(data[i:i + n], "big")
            i += n
        items.append(Tlv(cls, constructed, tag, data[i:i + length]))
        i += length
    return items


def der_int(v: bytes) -> int:
    return int.from_bytes(v, "big", signed=True) if v else 0


def authorization_list(data: bytes) -> dict[int, bytes]:
    """AuthorizationList: SEQUENCE of explicitly tagged fields -> {tag: inner DER}."""
    return {t.tag: t.value for t in der_items(data) if t.cls == 2}


# ---------------------------------------------------------------- KeyDescription

@dataclass
class KeyDescription:
    attestation_version: int
    security_level: str
    challenge: bytes
    packages: list[str] = field(default_factory=list)
    signer_digests: list[str] = field(default_factory=list)  # lowercase hex SHA-256
    device_locked: bool | None = None
    boot_state: str | None = None
    os_version: int | None = None
    os_patch_level: int | None = None


def parse_key_description(ext: bytes) -> KeyDescription:
    seq = der_items(ext)
    if len(seq) != 1 or seq[0].tag != 16:
        raise AttestationError("KeyDescription is not a SEQUENCE")
    f = der_items(seq[0].value)
    if len(f) < 8:
        raise AttestationError("KeyDescription is incomplete")
    kd = KeyDescription(
        attestation_version=der_int(f[0].value),
        security_level=SECURITY_LEVELS.get(der_int(f[1].value), "unknown"),
        challenge=f[4].value,
    )
    software, hardware = authorization_list(f[6].value), authorization_list(f[7].value)
    merged = {**software, **hardware}  # hardware-enforced values win
    # [709] attestationApplicationId: OCTET STRING { SEQUENCE { SET OF
    # AttestationPackageInfo { name, version }, SET OF signature digests } }
    if 709 in merged:
        octet = der_items(merged[709])[0].value
        app = der_items(der_items(octet)[0].value)
        for info in der_items(app[0].value):
            kd.packages.append(der_items(info.value)[0].value.decode("utf-8", "replace"))
        if len(app) > 1:
            kd.signer_digests = [d.value.hex() for d in der_items(app[1].value)]
    # [704] rootOfTrust: SEQUENCE { verifiedBootKey, deviceLocked, verifiedBootState, ... }
    if 704 in hardware:
        rot = der_items(der_items(hardware[704])[0].value)
        kd.device_locked = rot[1].value != b"\x00"
        kd.boot_state = BOOT_STATES.get(der_int(rot[2].value), "unknown")
    if 705 in hardware:
        kd.os_version = der_int(der_items(hardware[705])[0].value)
    if 706 in hardware:
        kd.os_patch_level = der_int(der_items(hardware[706])[0].value)
    return kd


# ---------------------------------------------------------------- chain

def _spki(cert: x509.Certificate) -> bytes:
    return cert.public_key().public_bytes(Encoding.DER, PublicFormat.SubjectPublicKeyInfo)


def load_roots(path: Path) -> list[bytes]:
    return [_spki(c) for c in x509.load_pem_x509_certificates(path.read_bytes())]


@dataclass
class AttestationResult:
    security_level: str
    strongbox: bool
    device_locked: bool | None
    boot_state: str | None
    signer: str
    os_version: int | None
    os_patch_level: int | None
    debug_build: bool


def verify_attestation(att: dict, payload: bytes, root_keys: list[bytes], release_signers: set[str],
                       debug_signers: set[str] = frozenset()) -> AttestationResult:
    """Raises AttestationError unless the chain, the KeyDescription and the payload signature are valid."""
    try:
        chain = [x509.load_der_x509_certificate(base64.b64decode(c)) for c in att["chain"]]
        signature = base64.b64decode(att["signature"])
    except Exception as e:  # noqa: BLE001 - any malformed input is a rejection
        raise AttestationError(f"malformed attestation: {e}") from e
    if len(chain) < 2:
        raise AttestationError("certificate chain too short")
    for cert, issuer in zip(chain, chain[1:]):
        try:
            cert.verify_directly_issued_by(issuer)
        except (ValueError, TypeError, InvalidSignature) as e:
            raise AttestationError(f"broken certificate chain at {cert.subject.rfc4514_string()}") from e
    if _spki(chain[-1]) not in root_keys:
        raise AttestationError("chain does not end at a Google hardware attestation root")

    leaf = chain[0]
    try:
        ext = leaf.extensions.get_extension_for_oid(KEY_DESCRIPTION_OID).value.value
    except x509.ExtensionNotFound as e:
        raise AttestationError("leaf certificate has no key attestation extension") from e
    kd = parse_key_description(ext)
    if kd.security_level not in ("tee", "strongbox"):
        raise AttestationError(f"key is not hardware-backed ({kd.security_level})")
    if kd.challenge != hashlib.sha256(payload).digest():
        raise AttestationError("attestation challenge does not match the payload")
    if PACKAGE not in kd.packages:
        raise AttestationError(f"key belongs to another app ({', '.join(kd.packages) or 'none'})")
    signers = set(kd.signer_digests)
    if signers & release_signers:
        signer, debug = "release", False
    elif signers & debug_signers:
        signer, debug = "debug", True
    else:
        raise AttestationError("app is not signed with the official release key")

    public_key = leaf.public_key()
    if not isinstance(public_key, ec.EllipticCurvePublicKey):
        raise AttestationError("unexpected key type")
    try:
        public_key.verify(signature, payload, ec.ECDSA(hashes.SHA256()))
    except InvalidSignature as e:
        raise AttestationError("payload signature is invalid") from e

    return AttestationResult(
        security_level=kd.security_level,
        strongbox=kd.security_level == "strongbox",
        device_locked=kd.device_locked,
        boot_state=kd.boot_state,
        signer=signer,
        os_version=kd.os_version,
        os_patch_level=kd.os_patch_level,
        debug_build=debug,
    )
