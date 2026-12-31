"""Independent Noise_XX_25519_AESGCM_SHA256 written from the spec, using the
`cryptography` package. Prints fixed-key test vectors that the C++ and Swift
versions must reproduce byte for byte."""

import hashlib, hmac, json, sys
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

H = lambda b: hashlib.sha256(b).digest()
M = lambda k, b: hmac.new(k, b, hashlib.sha256).digest()
pub = lambda k: k.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
dh = lambda k, p: k.exchange(X25519PublicKey.from_public_bytes(p))


def hkdf(ck, ikm):
    t = M(ck, ikm)
    a = M(t, b"\1")
    return a, M(t, a + b"\2")


class Sym:
    def __init__(s, prologue):
        s.h = s.ck = b"Noise_XX_25519_AESGCM_SHA256".ljust(32, b"\0")
        s.k = None
        s.n = 0
        s.mh(prologue)

    def mh(s, b):
        s.h = H(s.h + b)

    def mk(s, ikm):
        s.ck, s.k = hkdf(s.ck, ikm)
        s.n = 0

    def iv(s):
        v = b"\0" * 4 + s.n.to_bytes(8, "big")
        s.n += 1
        return v

    def enc(s, p):
        c = AESGCM(s.k).encrypt(s.iv(), p, s.h) if s.k else p
        s.mh(c)
        return c

    def dec(s, c):
        p = AESGCM(s.k).decrypt(s.iv(), c, s.h) if s.k else c
        s.mh(c)
        return p


def run(si, ei, sr, er, prologue, payloads):
    I, R = Sym(prologue), Sym(prologue)
    msgs = []
    # -> e
    m = pub(ei)
    I.mh(m)
    m += I.enc(payloads[0])
    msgs.append(m)
    R.mh(m[:32])
    assert R.dec(m[32:]) == payloads[0]
    # <- e, ee, s, es
    m = pub(er)
    R.mh(m)
    R.mk(dh(er, pub(ei)))
    m += R.enc(pub(sr))
    R.mk(dh(sr, pub(ei)))
    m += R.enc(payloads[1])
    msgs.append(m)
    I.mh(m[:32])
    I.mk(dh(ei, m[:32]))
    rs = I.dec(m[32:80])
    assert rs == pub(sr)
    I.mk(dh(ei, rs))
    assert I.dec(m[80:]) == payloads[1]
    # -> s, se
    m = I.enc(pub(si))
    I.mk(dh(si, pub(er)))
    m += I.enc(payloads[2])
    msgs.append(m)
    rs = R.dec(m[:48])
    assert rs == pub(si)
    R.mk(dh(er, rs))
    assert R.dec(m[48:]) == payloads[2]
    assert I.h == R.h and I.ck == R.ck
    return msgs, I.h, hkdf(I.ck, b"")


if __name__ == "__main__":
    ks = [H(b"porthole test " + n) for n in (b"si", b"ei", b"sr", b"er")]
    priv = [X25519PrivateKey.from_private_bytes(k) for k in ks]
    pay = [b"", b"hello from the mac", b"hello from the pc"]
    msgs, h, (k1, k2) = run(*priv, b"Porthole/1", pay)
    t = lambda k, n, p: AESGCM(k).encrypt(b"\0" * 4 + n.to_bytes(8, "big"), p, b"")
    nh, nv = H(b"nonce host"), H(b"nonce viewer")
    out = {f"priv_{n}": k.hex() for n, k in zip(("si", "ei", "sr", "er"), ks)}
    out |= {f"pub_{n}": pub(k).hex() for n, k in zip(("si", "ei", "sr", "er"), priv)}
    out |= {f"msg{i+1}": m.hex() for i, m in enumerate(msgs)}
    out |= {
        "hash": h.hex(),
        "i2r_0": t(k1, 0, b"first").hex(),
        "i2r_1": t(k1, 1, b"second").hex(),
        "r2i_0": t(k2, 0, b"reply").hex(),
    }
    out |= {
        "nonce_h": nh.hex(),
        "nonce_v": nv.hex(),
        "commit": H(nh + h).hex(),
        "sas": "%06d" % (int.from_bytes(M(h, b"porthole-sas" + nh + nv)[:8], "big") % 1000000),
    }
    if len(sys.argv) > 1:
        open(sys.argv[1], "w").write("".join(f"{k} {v}\n" for k, v in out.items()))
    else:
        print(json.dumps(out, indent=1))
