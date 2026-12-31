#!/usr/bin/env python3
"""Writes src/pbc/TrustAnchors.h, the BearSSL form of the root certificates in
src/pbc/RootCerts.h, for boards whose TLS takes trust anchors rather than PEM.

  python3 tools/make_trust_anchors.py

Needs the 'cryptography' package. Run it again whenever RootCerts.h changes.
"""
import pathlib
import re

from cryptography import x509
from cryptography.hazmat.primitives.asymmetric import ec, rsa

ROOT = pathlib.Path(__file__).resolve().parent.parent
src = (ROOT / "src/pbc/RootCerts.h").read_text()
pem = "".join(re.findall(r'"([^"]*)"', src)).replace("\\n", "\n")
certs = x509.load_pem_x509_certificates(pem.encode())

CURVES = {"secp256r1": "BR_EC_secp256r1", "secp384r1": "BR_EC_secp384r1", "secp521r1": "BR_EC_secp521r1"}


def arr(name, data):
    lines = []
    for i in range(0, len(data), 12):
        lines.append("    " + ", ".join("0x%02X" % b for b in data[i:i + 12]))
    return "static const unsigned char %s[] = {\n%s\n};\n" % (name, ",\n".join(lines))


def big(n):
    return n.to_bytes((n.bit_length() + 7) // 8, "big")


out = [
    "// PulseBrokerClient - the root certificates of RootCerts.h as BearSSL trust",
    "// anchors. Written by tools/make_trust_anchors.py; don't edit by hand.",
    "//",
    "// Copyright (c) 2026 PulseCore Engineering. MIT licence, see LICENSE.",
    "#ifndef PULSEBROKERCLIENT_TRUSTANCHORS_H",
    "#define PULSEBROKERCLIENT_TRUSTANCHORS_H",
    "",
    "#include <bearssl/bearssl.h>",
    "",
    "namespace pbc {",
    "",
]
entries = []
for i, c in enumerate(certs):
    name = c.subject.rfc4514_string()
    out.append("// %s" % name)
    out.append(arr("TA%d_DN" % i, c.subject.public_bytes()))
    key = c.public_key()
    if isinstance(key, rsa.RSAPublicKey):
        nums = key.public_numbers()
        out.append(arr("TA%d_RSA_N" % i, big(nums.n)))
        out.append(arr("TA%d_RSA_E" % i, big(nums.e)))
        entries.append(
            "    {{(unsigned char*)TA%(i)d_DN, sizeof TA%(i)d_DN}, BR_X509_TA_CA,\n"
            "     {BR_KEYTYPE_RSA, {.rsa = {(unsigned char*)TA%(i)d_RSA_N, sizeof TA%(i)d_RSA_N,"
            " (unsigned char*)TA%(i)d_RSA_E, sizeof TA%(i)d_RSA_E}}}}" % {"i": i}
        )
    elif isinstance(key, ec.EllipticCurvePublicKey):
        from cryptography.hazmat.primitives import serialization

        q = key.public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
        out.append(arr("TA%d_EC_Q" % i, q))
        entries.append(
            "    {{(unsigned char*)TA%(i)d_DN, sizeof TA%(i)d_DN}, BR_X509_TA_CA,\n"
            "     {BR_KEYTYPE_EC, {.ec = {%(c)s, (unsigned char*)TA%(i)d_EC_Q, sizeof TA%(i)d_EC_Q}}}}"
            % {"i": i, "c": CURVES[key.curve.name]}
        )
    else:
        raise SystemExit("unsupported key in " + name)

out.append("static const br_x509_trust_anchor TRUST_ANCHORS[] = {")
out.append(",\n".join(entries))
out.append("};")
out.append("static const size_t TRUST_ANCHOR_COUNT = sizeof(TRUST_ANCHORS) / sizeof(TRUST_ANCHORS[0]);")
out.append("")
out.append("}  // namespace pbc")
out.append("")
out.append("#endif")
(ROOT / "src/pbc/TrustAnchors.h").write_text("\n".join(out) + "\n")
print("wrote %d trust anchors" % len(certs))
