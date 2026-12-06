"""Symbol encoders + random content generation.

symbol_matrix(symbology, text, rng, **opts) -> (matrix np.uint8[h, w] 1 = dark, NO quiet zone, meta dict)
random_text(rng, symbology) -> (text, meta)  (meta: {"gs1": bool, "kind": str})
escape_text(s) -> zxing-style EscapeNonGraphical (ASCII controls -> <GS>, <LF>, ...)
"""
from __future__ import annotations

import numpy as np

from .code128 import code128_modules

try:
    import segno  # BSD-3-Clause
except ImportError as e:  # pragma: no cover
    raise ImportError("ml.synth needs segno: pip3 install --user segno==1.6.1") from e

SYMBOLOGIES = ("qr", "code128")

_NONGRAPH = ["NUL", "SOH", "STX", "ETX", "EOT", "ENQ", "ACK", "BEL", "BS", "HT", "LF", "VT", "FF",
             "CR", "SO", "SI", "DLE", "DC1", "DC2", "DC3", "DC4", "NAK", "SYN", "ETB", "CAN", "EM",
             "SUB", "ESC", "FS", "GS", "RS", "US"]


def escape_text(s: str) -> str:
    out = []
    for ch in s:
        c = ord(ch)
        if c < 32:
            out.append("<%s>" % _NONGRAPH[c])
        elif c == 127:
            out.append("<DEL>")
        else:
            out.append(ch)
    return "".join(out)


_UP = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
_LO = "abcdefghijklmnopqrstuvwxyz"
_DIG = "0123456789"
_WORDS = ("lot", "box", "scan", "item", "order", "pallet", "store", "web", "id", "ref", "sku",
          "batch", "ship", "pack", "code", "zone", "rack", "bin")


def _pick(rng, alphabet, n):
    idx = rng.integers(0, len(alphabet), size=n)
    return "".join(alphabet[i] for i in idx)


def _gtin14(rng):
    d = [int(x) for x in _pick(rng, _DIG, 13)]
    s = sum(v * (3 if i % 2 == 0 else 1) for i, v in enumerate(d))
    return "".join(map(str, d)) + str((10 - s % 10) % 10)


def random_text(rng, symbology: str):
    if symbology == "code128":
        kind = rng.choice(["numeric", "upper", "mixed", "gs1", "gs1"], p=[0.3, 0.2, 0.25, 0.15, 0.1])
        if kind == "numeric":
            return _pick(rng, _DIG, int(rng.integers(3, 11)) * 2), {"gs1": False, "kind": kind}
        if kind == "upper":
            return _pick(rng, _UP + _DIG + "-./ ", int(rng.integers(4, 13))), {"gs1": False, "kind": kind}
        if kind == "mixed":
            t = _pick(rng, _UP + _LO + _DIG + "-_.:/#", int(rng.integers(4, 12)))
            if rng.random() < 0.15:  # exercise set A / SHIFT with a control char
                pos = int(rng.integers(1, len(t)))
                t = t[:pos] + "\t" + t[pos:]
            return t, {"gs1": False, "kind": kind}
        # GS1-128
        if rng.random() < 0.4:
            t = "00" + _pick(rng, _DIG, 18)
        else:
            # keep symbols <= ~200 modules so they fit a 640 px frame at >= 2.5 px/module
            t = "01" + _gtin14(rng)
            r = rng.random()
            if r < 0.4:
                t += "10" + _pick(rng, _UP + _DIG, int(rng.integers(2, 6)))
            elif r < 0.6:  # variable-length lot followed by FNC1 (GS) separator + serial
                t += "10" + _pick(rng, _DIG, int(rng.integers(2, 4))) + "\x1d" + "21" + _pick(rng, _DIG, 4)
            elif r < 0.85:
                t += "17" + "2" + _pick(rng, _DIG, 5)
        return t, {"gs1": True, "kind": "gs1"}
    if symbology == "qr":
        kind = rng.choice(["url", "numeric", "alnum", "text"], p=[0.4, 0.15, 0.2, 0.25])
        if kind == "url":
            t = "https://%s.%s/%s" % (_pick(rng, _LO, int(rng.integers(3, 10))), rng.choice(["com", "io", "de", "org"]),
                                      _pick(rng, _LO + _DIG + _UP, int(rng.integers(4, 40))))
        elif kind == "numeric":
            t = _pick(rng, _DIG, int(rng.integers(8, 60)))
        elif kind == "alnum":
            t = _pick(rng, _UP + _DIG + " $%*+-./:", int(rng.integers(6, 50)))
        else:
            n = int(rng.integers(2, 9))
            t = " ".join(str(rng.choice(_WORDS)) + _pick(rng, _DIG, int(rng.integers(0, 4))) for _ in range(n))
        return t, {"gs1": False, "kind": kind}
    raise ValueError(symbology)


def symbol_matrix(symbology: str, text: str, rng=None, gs1: bool = False, ec=None, bar_height=None):
    """Returns (matrix, meta). Code128 matrix has shape (bar_height_modules, n_modules)."""
    if symbology == "qr":
        if ec is None:
            ec = "LMQH"[int(rng.choice(4, p=[0.3, 0.35, 0.2, 0.15]))] if rng is not None else "M"
        q = segno.make_qr(text, error=ec.lower(), boost_error=False)
        m = np.array(q.matrix, dtype=np.uint8)
        return m, {"version": int(q.version), "ec": ec}
    if symbology == "code128":
        row = code128_modules(text, gs1=gs1)
        n = row.size
        if bar_height is None:
            frac = float(rng.uniform(0.18, 0.4)) if rng is not None else 0.25
            bar_height = max(18, int(round(n * frac)))
        return np.repeat(row[None, :], bar_height, axis=0), {"n_modules": int(n)}
    raise ValueError(symbology)
