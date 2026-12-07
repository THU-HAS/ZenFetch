#!/usr/bin/env python3
"""
Experiment 2 driver: Controlled-State Cache Residency & SMT Isolation.
"""

import argparse
import csv
import json
import os
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def fmt_cmd(cmd):
    cwd = os.getcwd()
    out = []
    for i, tok in enumerate(cmd):
        s = str(tok)
        if os.path.isabs(s) and (s == cwd or s.startswith(cwd + os.sep)):
            rel = os.path.relpath(s, cwd)
            if (i == 0 or cmd[i - 1] in ("sudo", "-n")) and not rel.startswith("."):
                rel = "./" + rel
            out.append(rel)
        else:
            out.append(s)
    return shlex.join(out)


def parse_cpu_list(spec: str):
    cpus = []
    for part in spec.strip().split(","):
        if not part:
            continue
        if "-" in part:
            a, b = part.split("-", 1)
            cpus.extend(range(int(a), int(b) + 1))
        else:
            cpus.append(int(part))
    return cpus


def detect_topology(preferred_core=None):
    topo_root = Path("/sys/devices/system/cpu")
    candidates = []
    if preferred_core is not None:
        candidates.append(preferred_core)
    for d in sorted(topo_root.glob("cpu[0-9]*"), key=lambda p: int(p.name[3:])):
        cid = int(d.name[3:])
        if cid not in candidates:
            candidates.append(cid)

    for cid in candidates:
        sib_file = topo_root / f"cpu{cid}/topology/thread_siblings_list"
        l3_file = topo_root / f"cpu{cid}/cache/index3/shared_cpu_list"
        if not sib_file.exists():
            continue
        sibs = parse_cpu_list(sib_file.read_text())
        smt_sibs = [s for s in sibs if s != cid]
        if not smt_sibs:
            continue
        smt_core = smt_sibs[0]
        other_core = None
        if l3_file.exists():
            l3_cpus = parse_cpu_list(l3_file.read_text())
            for c in l3_cpus:
                if c != cid and c != smt_core:
                    other_core = c
                    break
        if other_core is None:
            for c in candidates:
                if c != cid and c != smt_core:
                    other_core = c
                    break
        return cid, smt_core, other_core
    return (preferred_core or 0), -1, (1 if (preferred_core or 0) == 0 else 0)


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_cache_residency(hist_csv: Path, triggers: dict, smt_iso: dict, out_dir: Path):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        import numpy as np
    except ImportError:
        print("[WARN] matplotlib/numpy not installed; skipping cache-residency plot.")
        return

    _apply_paper_style(plt)
    by_level = {}
    with hist_csv.open() as f:
        for row in csv.DictReader(f):
            by_level.setdefault(row["level"], []).append(int(row["cycles"]))

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(11.0, 3.3), gridspec_kw={"width_ratios": [1.2, 1.05]})
    colors = {
        "L1_Hit": "#1f77b4",
        "L2_Hit": "#ff7f0e",
        "Helper_SMT1": "#9467bd",
        "L3_OtherCore": "#2ca02c",
        "DRAM_Flushed": "#d62728",
    }
    hatches = {
        "L1_Hit": "",
        "L2_Hit": "//",
        "Helper_SMT1": "..",
        "L3_OtherCore": "xx",
        "DRAM_Flushed": "\\\\",
    }
    labels = {
        "L1_Hit": "L1D Hit (SMT 0)",
        "L2_Hit": "L2 Hit (L1D evicted)",
        "Helper_SMT1": "SMT 1 Helper (L2)",
        "L3_OtherCore": "L3 Hit (Other Core)",
        "DRAM_Flushed": "DRAM Miss (clflush)",
    }
    short_labels = {
        "L1_Hit": "L1D\nHit",
        "L2_Hit": "L2\nHit",
        "Helper_SMT1": "SMT1\nHelper",
        "L3_OtherCore": "L3\nHit",
        "DRAM_Flushed": "DRAM\nMiss",
    }

    hist_order = [k for k in ["L1_Hit", "L2_Hit", "Helper_SMT1", "L3_OtherCore", "DRAM_Flushed"]
                  if k in by_level and k in triggers]
    all_vals = [v for k in hist_order for v in by_level.get(k, []) if v < 1000]
    xmax = min(max(all_vals) + 40, 950) if all_vals else 900
    bin_width = max(6, int(xmax // 65))
    bins = np.arange(0, xmax + bin_width, bin_width)
    for lvl in hist_order:
        vals = [v for v in by_level[lvl] if v <= xmax]
        ax1.hist(vals, bins=bins, alpha=0.78, color=colors[lvl], label=labels[lvl],
                 edgecolor="black", linewidth=0.35, hatch=hatches[lvl])
    ax1.set_xlabel("Memory access latency (RDPRU)")
    ax1.set_ylabel("Frequency (of 128)")
    ax1.legend(fontsize=8.2, framealpha=0.9)
    ax1.grid(True, linestyle="--", alpha=0.4)

    bar_labels = [short_labels[k] for k in hist_order]
    bar_rates = [100.0 * triggers[k]["hits"] / max(triggers[k]["trials"], 1) for k in hist_order]
    bar_colors = [colors[k] for k in hist_order]
    bar_hatches = [hatches[k] for k in hist_order]
    split_x = len(bar_labels) - 0.5
    if smt_iso:
        bar_labels.extend(["Same\nSMT", "Cross\nSMT"])
        bar_rates.append(100.0 * smt_iso["same_smt_hits"] / max(smt_iso["trials"], 1))
        bar_rates.append(100.0 * smt_iso["cross_smt_hits"] / max(smt_iso["trials"], 1))
        bar_colors.extend(["royalblue", "#888888"])
        bar_hatches.extend(["", ".."])

    bars = ax2.bar(range(len(bar_labels)), bar_rates, color=bar_colors, alpha=0.88, width=0.56,
                   edgecolor="black", linewidth=0.5)
    for bar, h in zip(bars, bar_hatches):
        bar.set_hatch(h)
    ax2.set_xticks(range(len(bar_labels)))
    ax2.set_xticklabels(bar_labels, fontsize=8.4)
    ax2.set_ylim(0, 118)
    ax2.set_ylabel("Prefetch Trigger Rate (%)")
    ax2.grid(True, axis="y", linestyle="--", alpha=0.5)
    if smt_iso:
        ax2.axvline(split_x, color="black", linestyle=":", linewidth=1.0)
    for bar, r in zip(bars, bar_rates):
        ax2.text(bar.get_x() + bar.get_width() / 2, r + 2.5, f"{r:.0f}%",
                 ha="center", va="bottom", fontsize=8.8)

    fig.tight_layout(pad=0.5)
    fig.savefig(out_dir / "cache_residency.pdf", bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_dir / "cache_residency.png", dpi=200, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def main():
    ap = argparse.ArgumentParser(description="ZenFetch Exp 2: Cache Residency & SMT Isolation")
    ap.add_argument("-c", "--core", type=int, default=None, help="Primary logical CPU (with online SMT sibling)")
    ap.add_argument("-s", "--smt-core", type=int, default=None, help="SMT sibling logical CPU")
    ap.add_argument("-o", "--other-core", type=int, default=None, help="Different physical core sharing L3")
    ap.add_argument("-n", "--trials", type=int, default=25, help="Trials per condition (default: 25)")
    ap.add_argument("--out", type=Path, default=HERE / "results", help="Output directory")
    args = ap.parse_args()

    binary = HERE / "build" / "cache_smt_test"
    if not binary.exists():
        build_cmd = ["make", "-C", str(HERE), "all"]
        print(f"[CMD] {fmt_cmd(build_cmd)}", flush=True)
        subprocess.run(build_cmd, check=True)

    c0, s1, o2 = detect_topology(args.core)
    if args.core is not None and args.smt_core is not None:
        c0 = args.core
    elif args.core is not None and c0 != args.core:
        print(f"[Exp 2] Core {args.core} has no online SMT sibling; falling back to core0={c0}, smt1={s1}")
    if args.smt_core is not None:
        s1 = args.smt_core
    if args.other_core is not None:
        o2 = args.other_core

    args.out.mkdir(parents=True, exist_ok=True)
    hist_csv = args.out / "residency_hist.csv"

    cmd = [str(binary), "-c", str(c0), "-s", str(s1), "-o", str(o2),
           "-n", str(args.trials), "-f", str(hist_csv)]
    print(f"[Exp 2] Running on core0={c0}, smt1={s1}, other_core={o2}...")
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True, check=True)
    (args.out / "raw_output.txt").write_text(res.stdout)

    hist_stats = {}
    triggers = {}
    smt_iso = {}
    cal = {}
    for line in res.stdout.strip().splitlines():
        parts = line.split(",")
        tag = parts[0]
        kv = dict(p.split("=", 1) for p in parts[2:] if "=" in p) if tag in ("HIST", "TRIGGER") else dict(p.split("=", 1) for p in parts[1:] if "=" in p)
        kv_int = {k: int(v) for k, v in kv.items()}
        if tag == "CALIBRATION":
            cal = kv_int
        elif tag == "HIST":
            hist_stats[parts[1]] = kv_int
        elif tag == "TRIGGER":
            triggers[parts[1]] = kv_int
        elif tag == "SMT_ISOLATION":
            smt_iso = kv_int

    l1_rate = triggers["L1_Hit"]["hits"] / triggers["L1_Hit"]["trials"]
    l2_rate = triggers["L2_Hit"]["hits"] / triggers["L2_Hit"]["trials"]
    l3_rate = triggers["L3_OtherCore"]["hits"] / triggers["L3_OtherCore"]["trials"]
    dram_rate = triggers["DRAM_Flushed"]["hits"] / triggers["DRAM_Flushed"]["trials"]
    smt1_ok = True
    if "Helper_SMT1" in triggers:
        smt1_rate = triggers["Helper_SMT1"]["hits"] / triggers["Helper_SMT1"]["trials"]
        smt1_ok = (smt1_rate >= 0.8)
    else:
        smt1_ok = False
    smt_ok = False
    if smt_iso:
        smt_ok = (smt_iso["same_smt_hits"] >= int(0.8 * smt_iso["trials"]) and
                  smt_iso["cross_smt_hits"] <= int(0.15 * smt_iso["trials"]))
    else:
        print("[ERROR] No online SMT sibling detected; SMT must be enabled for Exp 2.", file=sys.stderr)

    passed = (l1_rate <= 0.15 and l2_rate >= 0.8 and smt1_ok and l3_rate >= 0.7 and dram_rate >= 0.8 and smt_ok)
    summary = {
        "experiment": "02_cache_smt_isolation",
        "topology": {"main_core": c0, "smt_core": s1, "other_core": o2},
        "calibration": cal,
        "latency_histograms": hist_stats,
        "trigger_by_residency": triggers,
        "smt_prefetcher_isolation": smt_iso,
        "passed": passed,
    }
    (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    plot_cache_residency(hist_csv, triggers, smt_iso, args.out)

    print("\n=== Experiment 2 Summary ===")
    for lvl, st in hist_stats.items():
        tr = triggers.get(lvl, {})
        print(f"  {lvl:14s}: median={st['median']:3d} cyc | prefetch trigger={tr.get('hits',0):2d}/{tr.get('trials',0)}")
    if smt_iso:
        print(f"  SMT Isolation : same_smt={smt_iso['same_smt_hits']}/{smt_iso['trials']}, "
              f"cross_smt={smt_iso['cross_smt_hits']}/{smt_iso['trials']}")
    print(f"  PASS: {passed}")
    print(f"  Outputs saved to: {args.out}")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
