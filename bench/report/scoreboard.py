#!/usr/bin/env python3
"""Short markdown scoreboard: ours vs zxing-vanilla (agent I, wave 2).

  python3 bench/report/scoreboard.py --out bench/report/SCOREBOARD.md \
      --suite quick:bench/out/ours-quick.json:bench/report/baselines/zxing-vanilla-quick.json \
      --suite full:bench/out/ours-full.json:bench/report/baselines/zxing-vanilla-full.json \
      --suite zxing-samples:bench/out/ours-zxing.json:bench/report/baselines/zxing-vanilla-zxing-samples.json \
      [--soak bench/out/soak-ours.json ...] [--replay bench/web/results/replay-wave2.json ...] [--ml bench/out/ml-only-quick.json]
      [--note "free text"]

Per suite: per-bucket read rate ours vs zxing (delta, flag when ours < zxing), false reads, median/p95 ms,
the hard aggregate, gate checks (P3: >= zxing on every bucket and +15 pts hard; P4: >= 85% on dark-0.15,
glare-large, blur-motion-8px) and the load average recorded by each run.
"""
import argparse
import datetime
import json
import os


def load(p):
    with open(p) as f:
        return json.load(f)


def pct(v):
    return "-" if v is None else "%.1f" % (100 * v)


def ms(v):
    return "-" if v is None else "%.2f" % v


P4_BUCKETS = ("dark-0.15", "glare-large", "blur-motion-8px")


def suite_section(name, ours, zx, full_table=True):
    L = []
    L.append("## %s (%d images)" % (name, ours["overall"]["n"]))
    L.append("")
    L.append("ours = `%s`, %s, threads %s, repeat %s, loadavg_1m **%s** · zxing = `%s`, loadavg_1m %s" % (
        ours.get("engine"), ours.get("date", "?"), ours.get("threads"), ours.get("repeat"), ours.get("loadavg_1m"),
        zx.get("engine"), zx.get("loadavg_1m")))
    L.append("")
    worse, rows = [], []
    for b in ours.get("bucket_order", list(ours["buckets"])):
        o, z = ours["buckets"][b], zx["buckets"].get(b)
        if z is None:
            continue
        orr, zrr = o.get("read_rate"), z.get("read_rate")
        d = None if orr is None or zrr is None else 100 * (orr - zrr)
        flag = ""
        if d is not None and d < -0.05:
            flag = " ▼"
            worse.append("%s (%.1f vs %.1f)" % (b, 100 * orr, 100 * zrr))
        rows.append("| %s | %d | %s | %s | %s%s | %d / %d | %s / %s | %s / %s |" % (
            b, o["n"], pct(zrr), pct(orr), "-" if d is None else "%+.1f" % d, flag, o["false_reads"], z["false_reads"],
            ms(z.get("ms_median")), ms(z.get("ms_p95")), ms(o.get("ms_median")), ms(o.get("ms_p95"))))
    if full_table:
        L.append("| bucket | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |")
        L.append("|---|---|---|---|---|---|---|---|")
        L.extend(rows)
    for agg in ("hard", "overall"):
        o, z = ours[agg], zx[agg]
        d = 100 * ((o["read_rate"] or 0) - (z["read_rate"] or 0))
        line = "| **%s** | %d | **%s** | **%s** | **%+.1f** | %d / %d | %s / %s | %s / %s |" % (
            agg.upper(), o["n"], pct(z["read_rate"]), pct(o["read_rate"]), d, o["false_reads"], z["false_reads"],
            ms(z.get("ms_median")), ms(z.get("ms_p95")), ms(o.get("ms_median")), ms(o.get("ms_p95")))
        if not full_table and agg == "hard":
            L.append("| aggregate | n | zxing % | ours % | Δ pts | false ours / zx | zxing med / p95 ms | ours med / p95 ms |")
            L.append("|---|---|---|---|---|---|---|---|")
        L.append(line)
    L.append("")
    hard_d = 100 * ((ours["hard"]["read_rate"] or 0) - (zx["hard"]["read_rate"] or 0))
    L.append("- P3 gate, ≥ zxing on every bucket: **%s**%s" % (
        "met" if not worse else "NOT met", "" if not worse else ": below on " + ", ".join(worse)))
    L.append("- P3 gate, +15 pts on hard: **%s** (%+.1f pts)" % ("met" if hard_d >= 15 else "NOT met", hard_d))
    p4 = [(b, ours["buckets"][b]["read_rate"]) for b in P4_BUCKETS if b in ours["buckets"]]
    if p4:
        L.append("- P4 gate, ≥ 85%% on %s: **%s** (%s)" % (
            "/".join(P4_BUCKETS), "met" if all(v is not None and v >= 0.85 for _, v in p4) else "NOT met",
            ", ".join("%s %s%%" % (b, pct(v)) for b, v in p4)))
    L.append("")
    return L, worse


SYMS = (("qr", "QR"), ("code128", "Code 128"))


def sym_rate(agg, sym):
    """(read, n) for one symbology in a bucket/aggregate JSON node, or None if it has none."""
    s = (agg.get("by_symbology") or {}).get(sym)
    return (s["read"], s["n"]) if s and s["n"] else None


def cmp_section(suite_name, engines):
    """engines: list of (label, json). One column per engine, per symbology.
    n/a = the engine does not support that symbology (its images are not run, never counted as misses);
    '-' = no items of that symbology in the bucket."""
    L = ["## Comparators on %s (read rate %%, per symbology)" % suite_name, ""]
    L.append("Open-source engines only. **n/a** = engine does not decode that symbology (not counted as a miss). "
             "Hard = every bucket except clean, angle-0, small-module-3px, negatives.")
    L.append("")
    buckets = engines[0][1].get("bucket_order", list(engines[0][1]["buckets"]))

    def cell(j, node, sym):
        if sym not in j.get("supports", ("qr", "code128")):
            return "n/a"
        r = sym_rate(node, sym)
        return "-" if r is None else "%.1f" % (100.0 * r[0] / r[1])

    for sym, symname in SYMS:
        L.append("### %s" % symname)
        L.append("")
        L.append("| bucket | " + " | ".join(l for l, _ in engines) + " |")
        L.append("|---" * (1 + len(engines)) + "|")
        for b in buckets:
            if b == "negatives" or not any(sym_rate(j["buckets"].get(b, {}), sym) for _, j in engines):
                continue
            L.append("| %s | %s |" % (b, " | ".join(cell(j, j["buckets"].get(b, {}), sym) for _, j in engines)))
        L.append("| **hard** | %s |" % " | ".join("**%s**" % cell(j, j["hard"], sym) for _, j in engines))
        L.append("")
    L.append("### Totals")
    L.append("")
    L.append("| engine | supports | QR hard % | C128 hard % | false reads (all images) | ms median / p95 | loadavg_1m |")
    L.append("|---|---|---|---|---|---|---|")
    for l, j in engines:
        L.append("| %s | %s | %s | %s | %d | %s / %s | %s |" % (
            l, "+".join(j.get("supports", ("qr", "code128"))), cell(j, j["hard"], "qr"), cell(j, j["hard"], "code128"),
            j["overall"]["false_reads"], ms(j["overall"].get("ms_median")), ms(j["overall"].get("ms_p95")), j.get("loadavg_1m")))
    L.append("")
    L.append("Timings are not comparable across engines: `ours` and `zxing-vanilla` are native C++ (1 thread, fastest of 3); "
             "the comparators run as WASM/JS on the headless Chrome main thread (see each baseline's `repeat` and `loadavg_1m`; "
             "the machine was shared with ML training, so read rates are the reliable column).")
    L.append("")
    return L


def soak_section(soaks):
    L = ["## False-read soak (generated negatives, `se-bench --soak`)", ""]
    L.append("| engine | frames | clips | size | wrong-content results | false frames | per frame | ms/frame med / p95 | wall | loadavg start / mean / end |")
    L.append("|---|---|---|---|---|---|---|---|---|---|")
    for s in soaks:
        la = s.get("loadavg_1m", {})
        L.append("| `%s` | %d | %d | %dx%d | **%d** | %d | %.2g | %s / %s | %.0f s | %s / %s / %s |" % (
            s["engine"], s["frames"], s["clips"], s["width"], s["height"], s["results"], s["false_frames"],
            s["false_per_frame"], ms(s.get("engine_ms_median")), ms(s.get("engine_ms_p95")), s["wall_s"],
            la.get("start"), la.get("mean"), la.get("end")))
    L.append("")
    for s in soaks:
        if s["false_reads"]:
            L.append("False reads for `%s` (first %d):" % (s["engine"], min(10, len(s["false_reads"]))))
            for f in s["false_reads"][:10]:
                L.append("- clip %d frame %d, %s [%s]: %s `%s`" % (f["clip"], f["frame"], f["kind"], f["variant"],
                                                                    f["symbology"], f["text"]))
            L.append("")
    return L


def replay_section(paths):
    L = ["## Browser replay (bench/web, headless Chrome, real worker + WASM)", ""]
    runs = []
    for p in paths:
        j = load(p)
        for r in j["results"]:
            r["_file"] = os.path.basename(p)
            runs.append(r)
    clips = sorted({r["clip"] for r in runs})
    backends = sorted({r["backend"] for r in runs}, key=lambda b: (b != "se", b))
    hdr = "| clip | " + " | ".join("%s f2fr / TTFR ms / wrong / med ms" % b for b in backends) + " |"
    L.append(hdr)
    L.append("|---" * (1 + len(backends)) + "|")
    f2 = {b: [] for b in backends}
    for c in clips:
        cells = []
        for b in backends:
            rs = [r for r in runs if r["clip"] == c and r["backend"] == b]
            if not rs:
                cells.append("-")
                continue
            r = rs[-1]
            pf = sorted(r.get("perFrameMs") or [0])
            med = pf[len(pf) // 2]
            if r.get("read"):
                f2[b].append(r["framesToFirstRead"])
                cells.append("%d / %.0f / %d / %.1f" % (r["framesToFirstRead"], r["timeToFirstReadMs"], r["wrongReads"], med))
            else:
                f2[b].append(None)
                cells.append("no read / - / %d / %.1f" % (r["wrongReads"], med))
        L.append("| %s | %s |" % (c.replace(".seclip", ""), " | ".join(cells)))
    L.append("")
    for b in backends:
        got = [v for v in f2[b] if v is not None]
        L.append("- `%s`: read %d/%d clips, frames-to-first-read median %s, wrong reads %d" % (
            b, len(got), len(f2[b]), sorted(got)[len(got) // 2] if got else "-",
            sum(r["wrongReads"] for r in runs if r["backend"] == b)))
    L.append("")
    return L


def ml_section(p):
    j = load(p)
    o, pos = j["overall"], j["positive_buckets"]
    return ["## ML localizer only (`se-bench --ml-only`, %s)" % j["suite"], "",
            "Recall **%s%%** at **%.2f FP/frame** (min_score %.3f, all buckets); negatives %.2f FP/frame; "
            "latency median %s ms / p95 %s ms native (loadavg %s, threads %s)." % (
                pct(pos["recall"]), o["fp_per_frame"], j["min_score"],
                j["buckets"].get("negatives", {}).get("fp_per_frame", float("nan")), ms(o["ms_median"]),
                ms(o["ms_p95"]), j["loadavg_1m"], j["threads"]), ""]


def real_section(engines):
    """Real iPhone clips, every frame of each clip with truth scored as a still: frames read / frames, false reads."""
    bk = engines[0][1]["bucket_order"]
    L = ["## Real iPhone clips (bench/web/clips/real, every frame scored as a still)", "",
         "A frame counts when the expected text is read; false = a wrong text. Clips without truth are skipped. "
         "Comparators are open source, run in headless Chrome on the main thread (bench/real/make_stills_suite.py, "
         "bench/web/scripts/run-stills.mjs). jsQR is QR only, quagga2 Code 128 only: `-` = not applicable.", "",
         "| clip | frames | " + " | ".join(e for e, _ in engines) + " |", "|---|---|" + "---|" * len(engines)]
    for b in bk:
        row = []
        for e, j in engines:
            a = j["buckets"].get(b)
            row.append("-" if not a or not a["n_pos"] else "%d (%d false)" % (a["read"], a["false_reads"]) if a["false_reads"] else "%d" % a["read"])
        L.append("| %s | %d | %s |" % (b, engines[0][1]["buckets"][b]["n"], " | ".join(row)))
    L.append("| **total** | | " + " | ".join("%d%s" % (j["overall"]["read"], " (%d false)" % j["overall"]["false_reads"] if j["overall"]["false_reads"] else "")
                                           for _, j in engines) + " |")
    L.append("")
    return L


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--suite", action="append", default=[], help="name:ours.json:zxing.json")
    ap.add_argument("--soak", action="append", default=[])
    ap.add_argument("--replay", action="append", default=[])
    ap.add_argument("--cmp", action="append", default=[], help="suite:label:path.json comparator baseline (open-source engines)")
    ap.add_argument("--real", action="append", default=[], help="label:path.json real-clip stills run (first = row order)")
    ap.add_argument("--ml")
    ap.add_argument("--note", action="append", default=[])
    ap.add_argument("--compact", action="append", default=[], help="suite names printed without the per-bucket table")
    a = ap.parse_args()
    L = ["# Scoreboard: ours vs zxing-vanilla", "",
         "Generated %s by `bench/report/scoreboard.py` (agent I). Native Intel i7, other agents sharing the CPU: "
         "**read the load average next to every timing**." % datetime.datetime.now().strftime("%Y-%m-%d %H:%M"), ""]
    for n in a.note:
        L.append("> " + n)
        L.append("")
    head = []
    cmp_for = {}
    for spec in a.cmp:
        sname, label, path = spec.split(":", 2)
        if os.path.exists(path):
            cmp_for.setdefault(sname, []).append((label, load(path)))
    for spec in a.suite:
        name, op, zp = spec.split(":")
        ours, zx = load(op), load(zp)
        sec, worse = suite_section(name, ours, zx, full_table=name not in a.compact)
        head.append("| %s | %s | %s | %+.1f | %s | %d / %d | %s / %s | %s / %s |" % (
            name, pct(zx["hard"]["read_rate"]), pct(ours["hard"]["read_rate"]),
            100 * ((ours["hard"]["read_rate"] or 0) - (zx["hard"]["read_rate"] or 0)),
            len(worse), ours["overall"]["false_reads"], zx["overall"]["false_reads"],
            ms(zx["overall"]["ms_median"]), ms(zx["overall"]["ms_p95"]), ms(ours["overall"]["ms_median"]),
            ms(ours["overall"]["ms_p95"])))
        L.extend(sec)
        if name in cmp_for:
            L.extend(cmp_section(name, [("ours", ours), ("zxing-vanilla", zx)] + cmp_for[name]))
    if head:
        summary = ["## Headline", "",
                   "| suite | zxing hard % | ours hard % | Δ pts | buckets below zxing | false ours / zxing | zxing med / p95 ms | ours med / p95 ms |",
                   "|---|---|---|---|---|---|---|---|"] + head + [""]
        L[4 + 2 * len(a.note):4 + 2 * len(a.note)] = summary
    if a.soak:
        L.extend(soak_section([load(p) for p in a.soak]))
    if a.replay:
        L.extend(replay_section(a.replay))
    if a.real:
        L.extend(real_section([(x.split(":", 1)[0], load(x.split(":", 1)[1])) for x in a.real]))
    if a.ml:
        L.extend(ml_section(a.ml))
    with open(a.out, "w") as f:
        f.write("\n".join(L) + "\n")
    print("wrote", a.out)


if __name__ == "__main__":
    main()
