"""Code 128 encoder (ISO/IEC 15417): sets A/B/C with minimal-length switching
(dynamic programming over code sets, incl. SHIFT), mod-103 checksum, GS1-128 via FNC1.

Public:
    encode_code128(data, gs1=False) -> list[int] module widths (bar, space, bar, ...)
    code128_modules(data, gs1=False) -> np.uint8[N] 1 = dark module (no quiet zone)
    codewords(data, gs1=False) -> list[int] symbol values incl. start, checksum, stop

`data` is an ASCII str (code points 0..127). For GS1-128 pass gs1=True; the
FNC1 separator between variable-length AIs is written as '\\x1d' (GS) in `data`,
which is also how zxing reports it in the decoded text.
"""
from __future__ import annotations

import numpy as np

# ISO/IEC 15417 Table 1, values 0..106 (106 = stop, followed by a final 2-module bar).
PATTERNS = (
    "212222 222122 222221 121223 121322 131222 122213 122312 132212 221213 "
    "221312 231212 112232 122132 122231 113222 123122 123221 223211 221132 "
    "221231 213212 223112 312131 311222 321122 321221 312212 322112 322211 "
    "212123 212321 232121 111323 131123 131321 112313 132113 132311 211313 "
    "231113 231311 112133 112331 132131 113123 113321 133121 313121 211331 "
    "231131 213113 213311 213131 311123 311321 331121 312113 312311 332111 "
    "314111 221411 431111 111224 111422 121124 121421 141122 141221 112214 "
    "112412 122114 122411 142112 142211 241211 221114 413111 241112 134111 "
    "111242 121142 121241 114212 124112 124211 411212 421112 421211 212141 "
    "214121 412121 111143 111341 131141 114113 114311 411113 411311 113141 "
    "114131 311141 411131 211412 211214 211232 233111"
).split()
assert len(PATTERNS) == 107

START = {"A": 103, "B": 104, "C": 105}
STOP = 106
FNC1 = 102
SHIFT = 98
SWITCH = {  # value of "Code X" in the current set
    "A": {"B": 100, "C": 99},
    "B": {"A": 101, "C": 99},
    "C": {"A": 101, "B": 100},
}
_FNC1_MARK = "\x00FNC1"  # internal token


def _val(ch: str, cs: str):
    c = ord(ch)
    if cs == "A":
        if 32 <= c <= 95:
            return c - 32
        if 0 <= c < 32:
            return c + 64
        return None
    if cs == "B":
        if 32 <= c <= 127:
            return c - 32
        return None
    return None


def _tokens(data: str, gs1: bool):
    toks = []
    if gs1:
        toks.append(_FNC1_MARK)
    for ch in data:
        if ord(ch) > 127:
            raise ValueError("Code128 encoder supports ASCII only (no FNC4)")
        if gs1 and ch == "\x1d":
            toks.append(_FNC1_MARK)
        else:
            toks.append(ch)
    return toks


def codewords(data: str, gs1: bool = False) -> list:
    toks = _tokens(data, gs1)
    n = len(toks)
    if n == 0:
        raise ValueError("empty data")
    INF = 1 << 30
    sets = ("A", "B", "C")
    # cost[i][s] = min symbols to encode toks[i:] when currently in set s
    cost = [[INF] * 3 for _ in range(n + 1)]
    choice = [[None] * 3 for _ in range(n + 1)]
    for si in range(3):
        cost[n][si] = 0

    def isdig(i):
        return i < n and toks[i] != _FNC1_MARK and toks[i].isdigit()

    for i in range(n - 1, -1, -1):
        # first pass: direct encodings; second pass: switches (switch never chained twice optimally)
        for si, s in enumerate(sets):
            best, bc = INF, None
            t = toks[i]
            if t == _FNC1_MARK:
                best, bc = 1 + cost[i + 1][si], ("fnc1",)
            elif s == "C":
                if isdig(i) and isdig(i + 1):
                    best, bc = 1 + cost[i + 2][si], ("pair",)
            else:
                if _val(t, s) is not None:
                    best, bc = 1 + cost[i + 1][si], ("char",)
                other = "B" if s == "A" else "A"
                if _val(t, other) is not None and 2 + cost[i + 1][si] < best:
                    best, bc = 2 + cost[i + 1][si], ("shift", other)
            cost[i][si], choice[i][si] = best, bc
        for _ in range(2):
            for si, s in enumerate(sets):
                for ti, t2 in enumerate(sets):
                    if ti == si:
                        continue
                    c = 1 + cost[i][ti]
                    if c < cost[i][si]:
                        cost[i][si], choice[i][si] = c, ("switch", t2)

    # choose start set
    start_si = min(range(3), key=lambda k: (cost[0][k], k == 2 and False))
    s = sets[start_si]
    out = [START[s]]
    i = 0
    while i < n:
        si = sets.index(s)
        ch = choice[i][si]
        kind = ch[0]
        if kind == "switch":
            out.append(SWITCH[s][ch[1]])
            s = ch[1]
            continue
        t = toks[i]
        if kind == "fnc1":
            out.append(FNC1)
            i += 1
        elif kind == "pair":
            out.append(int(toks[i] + toks[i + 1]))
            i += 2
        elif kind == "char":
            out.append(_val(t, s))
            i += 1
        elif kind == "shift":
            out.append(SHIFT)
            out.append(_val(t, ch[1]))
            i += 1
        else:  # pragma: no cover
            raise RuntimeError("unencodable")
    chk = out[0]
    for k, v in enumerate(out[1:], start=1):
        chk += k * v
    out.append(chk % 103)
    out.append(STOP)
    return out


def encode_code128(data: str, gs1: bool = False) -> list:
    widths = []
    for v in codewords(data, gs1):
        widths.extend(int(c) for c in PATTERNS[v])
    widths.append(2)  # final bar of the stop pattern
    return widths


def code128_modules(data: str, gs1: bool = False) -> np.ndarray:
    widths = encode_code128(data, gs1)
    out = []
    dark = 1
    for w in widths:
        out.extend([dark] * w)
        dark ^= 1
    return np.array(out, dtype=np.uint8)


def gs1_hri(data: str) -> str:
    """Best-effort human readable form '(01)...(21)...' is not needed for matching; kept simple."""
    return data.replace("\x1d", "")
