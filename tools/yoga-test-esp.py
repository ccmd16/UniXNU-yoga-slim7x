#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Protect an ESP containing a disposable UniXNU test user before upload."""
import base64
import hashlib
import os
from pathlib import Path
import sys
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

RECIPIENT = '2257f6c3a4760f4d3b5c2f47bb7f770dfb2e74c85e45dd718b91b160f8214da5'
LABEL = b'UniXNU-Yoga-83ED-v1'


def derive(private, peer, aad):
    return HKDF(algorithm=hashes.SHA256(), length=32, salt=None, info=aad).derive(
        private.exchange(X25519PublicKey.from_public_bytes(peer)))


def seal(recipient, plaintext, revision):
    if hashlib.sha256(recipient).hexdigest() != RECIPIENT:
        raise ValueError('unexpected build recipient')
    ephemeral = X25519PrivateKey.generate()
    sender = ephemeral.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    nonce = os.urandom(12)
    aad = LABEL + bytes.fromhex(revision) + sender
    return sender + nonce + AESGCM(derive(ephemeral, recipient, aad)).encrypt(nonce, plaintext, aad)


def unseal(secret, blob, revision):
    sender, nonce = blob[:32], blob[32:44]
    aad = LABEL + bytes.fromhex(revision) + sender
    return AESGCM(derive(X25519PrivateKey.from_private_bytes(secret), sender, aad)).decrypt(nonce, blob[44:], aad)


if __name__ == '__main__':
    payload = Path(sys.argv[1])
    recipient = base64.b64decode(os.environ['YOGA_RECIPIENT'], validate=True)
    protected = seal(recipient, payload.read_bytes(), os.environ['GITHUB_SHA'])
    with payload.with_suffix('.sealed').open('xb') as output:
        output.write(protected)
    print('Sealed test ESP, SHA256', hashlib.sha256(protected).hexdigest())
