#!/usr/bin/env python3
"""se-bench report generator (P2.7). Owner: agent C.

  python3 bench/report/report.py A.json [B.json ...] [--baseline base.json] [--html out.html]
                                 [--fail-on-regression] [--rr-tol 2.0] [--p95-tol 5.0] [--p95-abs-ms 0.5]

Builds an HTML table (buckets x engines/reports) with read rate, false reads, median and p95 ms, plus a
diff against a baseline report with regression flags:
  * read rate drop  > rr-tol percentage points (default 2.0)
  * p95 increase    > p95-tol percent (default 5%) AND > p95-abs-ms (default 0.5 ms; ignores timer noise on tiny values)
  * any new false read on a bucket where the baseline had none
Prints a text summary. With --fail-on-regression the exit code is 1 when any report regresses.
"""
import argparse
import html
import json
import os
import sys


def load(p):
    with open(p) as f:
        r = json.load(f)
    r["_path"] = p
    return r


def label(r):
    return "%s · %s" % (r.get("engine", "?"), os.path.basename(r["_path"]))


def pct(v):
    return "-" if v is None else "%.1f" % (100 * v)


def compare(rep, base, a):
    """Returns {bucket: [flags]} and a list of text lines."""
    flags, lines = {}, []
    for b, cur in rep["buckets"].items():
        ref = base["buckets"].get(b)
        if not ref:
            continue
        f = []
        if cur.get("read_rate") is not None and ref.get("read_rate") is not None:
            d = 100 * (cur["read_rate"] - ref["read_rate"])
            if d < -a.rr_tol:
                f.append("read %.1f pts" % d)
        p0, p1 = ref.get("ms_p95", 0) or 0, cur.get("ms_p95", 0) or 0
        if p0 > 0 and (p1 - p0) / p0 * 100 > a.p95_tol and p1 - p0 > a.p95_abs_ms:
            f.append("p95 +%.0f%%" % ((p1 - p0) / p0 * 100))
        if cur.get("false_reads", 0) > 0 and ref.get("false_reads", 0) == 0:
            f.append("%d new false reads" % cur["false_reads"])
        if f:
            flags[b] = f
            lines.append("  REGRESSION %-22s %s" % (b, "; ".join(f)))
    return flags, lines


CSS = """
:root{--bg:#fff;--fg:#1d1d1f;--mut:#6b6b70;--line:#e3e3e8;--good:#1a7f37;--bad:#c62828;--badbg:#fde8e8;--goodbg:#e6f4ea;--head:#f6f6f8}
@media (prefers-color-scheme: dark){:root{--bg:#161618;--fg:#ececf0;--mut:#9a9aa3;--line:#2e2e33;--good:#5fd38a;--bad:#ff7b7b;--badbg:#3a1d1d;--goodbg:#173322;--head:#1f1f23}}
body{background:var(--bg);color:var(--fg);font:14px/1.45 -apple-system,system-ui,Segoe UI,Roboto,sans-serif;margin:24px 16px}
h1{font-size:20px;margin:0 0 4px} .mut{color:var(--mut)} table{border-collapse:collapse;margin:16px 0;font-variant-numeric:tabular-nums}
th,td{border-bottom:1px solid var(--line);padding:4px 10px;text-align:right;white-space:nowrap} th{background:var(--head);position:sticky;top:0}
td.b,th.b{text-align:left} .wrap{overflow-x:auto} .bad{background:var(--badbg);color:var(--bad);font-weight:600}
.up{color:var(--good)} .down{color:var(--bad)} .bar{display:inline-block;height:8px;background:currentColor;opacity:.35;margin-left:6px;vertical-align:middle}
tr.sum td{font-weight:600;border-top:2px solid var(--line)}
"""


def build_html(reports, base, allflags, a):
    buckets = []
    for r in ([base] if base else []) + reports:
        for b in r.get("bucket_order", list(r["buckets"])):
            if b not in buckets:
                buckets.append(b)
    cols = ([("baseline", base)] if base else []) + [(label(r), r) for r in reports]
    h = ["<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>",
         "<title>se-bench report</title><style>%s</style></head><body>" % CSS,
         "<h1>se-bench report</h1><div class=mut>"]
    for name, r in cols:
        h.append("<div><b>%s</b>: engine <code>%s</code>, suite <code>%s</code>, %s, threads %s</div>" % (
            html.escape(name), html.escape(r.get("engine", "?")), html.escape(str(r.get("suite"))), html.escape(r.get("date", "")), r.get("threads")))
    for name, r in cols:
        la = r.get("loadavg_1m")
        if la is not None and la > (os.cpu_count() or 8):
            h.append("<div class=down>%s: host load average %.1f during the run; latency numbers are unreliable.</div>" % (html.escape(name), la))
    h.append("<div>Regression rule: read rate &minus;%.1f pts, p95 +%.0f%% (and +%.1f ms), new false reads.</div></div>" % (a.rr_tol, a.p95_tol, a.p95_abs_ms))
    h.append("<div class=wrap><table><tr><th class=b rowspan=2>bucket</th>")
    for name, _ in cols:
        h.append("<th colspan=%d>%s</th>" % (5 if (base and _ is not base) else 4, html.escape(name)))
    h.append("</tr><tr>")
    for name, r in cols:
        h.append("<th>read %</th><th>false</th><th>med ms</th><th>p95 ms</th>")
        if base and r is not base:
            h.append("<th>&Delta; read</th>")
    h.append("</tr>")

    def row(b, getter, cls=""):
        out = ["<tr class='%s'><td class=b>%s</td>" % (cls, html.escape(b))]
        for name, r in cols:
            s = getter(r)
            if s is None:
                out.append("<td>-</td>" * (5 if (base and r is not base) else 4))
                continue
            fl = allflags.get(id(r), {}).get(b, [])
            rr = s.get("read_rate")
            bad_rr = any(x.startswith("read") for x in fl)
            bad_p95 = any(x.startswith("p95") for x in fl)
            bad_f = any("false" in x for x in fl)
            w = int(60 * rr) if rr is not None else 0
            out.append("<td class='%s' title='%s'>%s<span class=bar style='width:%dpx'></span></td>" % (
                "bad" if bad_rr else "", html.escape("; ".join(fl)), pct(rr), w))
            out.append("<td class='%s'>%d</td>" % ("bad" if bad_f else "", s.get("false_reads", 0)))
            out.append("<td>%.2f</td><td class='%s'>%.2f</td>" % (s.get("ms_median", 0), "bad" if bad_p95 else "", s.get("ms_p95", 0)))
            if base and r is not base:
                ref = getter(base)
                if ref and rr is not None and ref.get("read_rate") is not None:
                    d = 100 * (rr - ref["read_rate"])
                    out.append("<td class='%s'>%+.1f</td>" % ("up" if d > 0.05 else "down" if d < -0.05 else "", d))
                else:
                    out.append("<td>-</td>")
        out.append("</tr>")
        return "".join(out)

    for b in buckets:
        h.append(row(b, lambda r, b=b: r["buckets"].get(b)))
    h.append(row("HARD (excl. clean/angle-0/small-3px/negatives)", lambda r: r.get("hard"), "sum"))
    h.append(row("OVERALL", lambda r: r.get("overall"), "sum"))
    h.append("</table></div>")
    # per-symbology breakdown
    h.append("<h2 style='font-size:16px'>Read rate by symbology</h2><div class=wrap><table><tr><th class=b>bucket</th>")
    syms = ["qr", "code128"]
    for name, _ in cols:
        for s in syms:
            h.append("<th>%s<br><span class=mut>%s</span></th>" % (s, html.escape(name)))
    h.append("</tr>")
    for b in buckets:
        h.append("<tr><td class=b>%s</td>" % html.escape(b))
        for name, r in cols:
            for s in syms:
                v = (r["buckets"].get(b) or {}).get("by_symbology", {}).get(s)
                h.append("<td>%s</td>" % (pct(v["read_rate"]) if v else "-"))
        h.append("</tr>")
    h.append("</table></div></body></html>")
    return "\n".join(h)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("reports", nargs="+")
    ap.add_argument("--baseline")
    ap.add_argument("--html")
    ap.add_argument("--fail-on-regression", action="store_true")
    ap.add_argument("--rr-tol", type=float, default=2.0)
    ap.add_argument("--p95-tol", type=float, default=5.0)
    ap.add_argument("--p95-abs-ms", type=float, default=0.5)
    a = ap.parse_args(argv)
    reports = [load(p) for p in a.reports]
    base = load(a.baseline) if a.baseline else None
    allflags, any_reg = {}, False
    for r in reports:
        o = r.get("overall", {})
        print("%s: overall read %s%%, hard %s%%, false %d, p95 %.2f ms" % (
            label(r), pct(o.get("read_rate")), pct(r.get("hard", {}).get("read_rate")), o.get("false_reads", 0), o.get("ms_p95", 0)))
        la = r.get("loadavg_1m")
        if la is not None and la > (os.cpu_count() or 8):
            print("  WARNING: load average %.1f during the run; p95 flags are unreliable" % la)
        if base:
            fl, lines = compare(r, base, a)
            allflags[id(r)] = fl
            if lines:
                any_reg = True
                print("\n".join(lines))
            else:
                print("  no regressions vs %s" % os.path.basename(a.baseline))
    if a.html:
        with open(a.html, "w") as f:
            f.write(build_html(reports, base, allflags, a))
        print("wrote", a.html)
    return 1 if (any_reg and a.fail_on_regression) else 0


if __name__ == "__main__":
    sys.exit(main())
