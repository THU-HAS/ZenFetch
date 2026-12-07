#!/usr/bin/env python3
"""
Experiment 3 driver: Physical-Address Indexing & 12-Bit IPA Hash Recovery.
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


def read_nr_hugepages():
    p = Path("/proc/sys/vm/nr_hugepages")
    return int(p.read_text().strip()) if p.exists() else 0


def set_nr_hugepages(val: int, use_sudo: bool):
    cmd = (["sudo", "-n"] if use_sudo else []) + ["sh", "-c", f"echo {val} > /proc/sys/vm/nr_hugepages"]
    print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
    res = subprocess.run(cmd, capture_output=True, text=True)
    return res.returncode == 0


def maybe_sudo_prefix(use_sudo: bool):
    if os.geteuid() == 0:
        return []
    if use_sudo:
        chk = subprocess.run(["sudo", "-n", "true"], capture_output=True)
        if chk.returncode == 0:
            return ["sudo", "-n"]
    return []


def _apply_paper_style(plt):
    plt.rcParams["font.family"] = "serif"
    plt.rcParams["font.serif"] = [
        "Linux Libertine", "Libertinus Serif", "Liberation Serif", "Nimbus Roman", "DejaVu Serif"
    ]
    plt.rcParams["font.size"] = 10.5
    plt.rcParams["axes.linewidth"] = 0.8


def plot_hash_recovery(va_pa: dict, sweep_csv: Path, step2_bits: list, validate: dict, out_dir: Path):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        import numpy as np
    except ImportError:
        print("[WARN] matplotlib/numpy not installed; skipping hash recovery plot.")
        return

    _apply_paper_style(plt)
    fig, axes = plt.subplots(1, 3, figsize=(12.2, 3.4))

    # Panel A: VA vs PA indexing
    ax = axes[0]
    order = ["pre_cow_same_va_same_pa", "post_cow_same_va_diff_pa", "alias_diff_va_same_pa"]
    labels = ["Same VA\nSame PA\n(Pre-CoW)", "Same VA\nDiff PA\n(Post-CoW)", "Diff VA\nSame PA\n(Alias)"]
    rates = [100.0 * va_pa[k]["hits"] / max(va_pa[k]["trials"], 1) for k in order]
    colors = ["#1f77b4", "lightcoral", "#1f77b4"]
    hatches = ["", "//", ""]
    bars = ax.bar(range(3), rates, color=colors, alpha=0.9, width=0.52, edgecolor="black", linewidth=0.5)
    for b, h in zip(bars, hatches):
        b.set_hatch(h)
    ax.set_xticks(range(3))
    ax.set_xticklabels(labels, fontsize=8.8)
    ax.set_ylim(0, 118)
    ax.set_ylabel("Out-of-Place Trigger Rate (%)")
    ax.set_xlabel("(a) VA vs. PA Indexing")
    ax.grid(True, axis="y", linestyle="--", alpha=0.5)
    for b, r in zip(bars, rates):
        ax.text(b.get_x() + b.get_width() / 2, r + 2.5, f"{r:.0f}%",
                ha="center", va="bottom", fontsize=9)

    # Panel B: Step 1 4 KB sweep
    ax = axes[1]
    if sweep_csv.exists():
        offs, hit_rates = [], []
        with sweep_csv.open() as f:
            for row in csv.DictReader(f):
                offs.append(int(row["offset"]))
                hit_rates.append(100.0 * int(row["hits"]) / max(int(row["reps"]), 1))
        ax.plot(offs, hit_rates, color="#1f77b4", linewidth=1.1)
        peaks = [(o, r) for o, r in zip(offs, hit_rates) if r >= 60]
        if peaks:
            ax.plot([p[0] for p in peaks], [p[1] for p in peaks],
                    "r*", markersize=9, zorder=5,
                    label=f"Collision (0x{peaks[0][0]:03x})")
            ax.legend(loc="upper right", fontsize=8.5, framealpha=0.9)
    ax.set_xlim(0, 4096)
    ax.set_ylim(-5, 115)
    ax.set_xlabel("(b) Candidate Offset in 4 KB Page")
    ax.set_ylabel("Collision Hit Rate (%)")
    ax.grid(True, linestyle="--", alpha=0.45)

    # Panel C: Step 2 Huge-Page Bit-Flip XOR Recovery Matrix
    ax = axes[2]
    if step2_bits:
        mat = np.zeros((9, 12), dtype=int)
        for row in step2_bits:
            b = row["pa_bit"] - 12
            xor_val = row["observed_xor"]
            for j in range(12):
                if (xor_val >> j) & 1:
                    mat[b, j] = 1
        ax.imshow(mat, cmap="Purples", interpolation="nearest", aspect="auto", vmin=0, vmax=1)
        ax.set_xticks(range(12))
        ax.set_xticklabels([f"b{j}" for j in range(12)], fontsize=8)
        ax.set_yticks(range(9))
        ax.set_yticklabels([f"PA[{12+i}]" for i in range(9)], fontsize=8.2)
        ax.set_xlabel("(c) Compensating Flip Bit in PA[0:11]")
        ax.grid(False)
    else:
        ax.text(0.5, 0.5, "Step 2 skipped\n(unprivileged / no hugepages)", ha="center", va="center", fontsize=9.5)
        ax.set_xticks([])
        ax.set_yticks([])
        ax.set_xlabel("(c) 2 MiB Huge-Page Bit Flips")

    fig.tight_layout(pad=0.5)
    fig.savefig(out_dir / "hash_recovery.pdf", bbox_inches="tight", pad_inches=0.05)
    fig.savefig(out_dir / "hash_recovery.png", dpi=200, bbox_inches="tight", pad_inches=0.05)
    plt.close(fig)


def parse_kv(line: str):
    parts = line.strip().split(",")
    tag = parts[0]
    kv = {}
    name = None
    start = 1
    if tag == "COND":
        name = parts[1]
        start = 2
    for p in parts[start:]:
        if "=" in p:
            k, v = p.split("=", 1)
            if v == "none":
                kv[k] = None
            else:
                try:
                    kv[k] = int(v, 0)
                except ValueError:
                    kv[k] = v
    return tag, name, kv


def main():
    ap = argparse.ArgumentParser(description="ZenFetch Exp 3: PA Indexing & Hash Recovery")
    ap.add_argument("-c", "--core", type=int, default=0, help="CPU core to pin (default: 0)")
    ap.add_argument("-n", "--validate-pairs", type=int, default=1000, help="Random IPA pairs for Step 3 validation (default: 1000)")
    ap.add_argument("--no-sudo", action="store_true", help="Do not attempt passwordless sudo for pagemap/hugepages")
    ap.add_argument("-o", "--out", type=Path, default=HERE / "results", help="Output directory")
    args = ap.parse_args()

    build_dir = HERE / "build"
    for b in ("va_vs_pa", "hash_recovery"):
        if not (build_dir / b).exists():
            build_cmd = ["make", "-C", str(HERE), "all"]
            print(f"[CMD] {fmt_cmd(build_cmd)}", flush=True)
            subprocess.run(build_cmd, check=True)
            break

    args.out.mkdir(parents=True, exist_ok=True)
    prefix = [] if args.no_sudo else maybe_sudo_prefix(True)

    # 1. VA vs PA indexing check
    print(f"[Exp 3A] Running VA-vs.-PA fork/CoW/memfd test on core {args.core}...")
    cmd_vp = prefix + [str(build_dir / "va_vs_pa"), "-c", str(args.core), "-n", "30"]
    print(f"[CMD] {fmt_cmd(cmd_vp)}", flush=True)
    res_vp = subprocess.run(cmd_vp, capture_output=True, text=True, check=True)
    (args.out / "va_vs_pa.txt").write_text(res_vp.stdout)
    va_pa = {}
    for line in res_vp.stdout.splitlines():
        tag, name, kv = parse_kv(line)
        if tag == "COND":
            va_pa[name] = kv

    # 2. Step 1: 4 KB full sweep (4,092 offsets)
    sweep_csv = args.out / "step1_sweep.csv"
    print(f"[Exp 3B Step 1] Sweeping all 4,092 offsets on a 4 KB page (core {args.core})...")
    cmd_s1 = prefix + [str(build_dir / "hash_recovery"), "-c", str(args.core),
                       "-m", "step1", "-f", str(sweep_csv)]
    print(f"[CMD] {fmt_cmd(cmd_s1)}", flush=True)
    res_s1 = subprocess.run(cmd_s1, capture_output=True, text=True)
    (args.out / "step1.txt").write_text(res_s1.stdout + res_s1.stderr)
    step1_summary = {}
    step1_hits = []
    for line in res_s1.stdout.splitlines():
        tag, _, kv = parse_kv(line)
        if tag == "STEP1_HIT":
            step1_hits.append(kv)
        elif tag == "STEP1_SUMMARY":
            step1_summary = kv

    # 3. Step 2: 2 MiB huge-page differential bit-flip test
    orig_hp = read_nr_hugepages()
    allocated_hp = False
    if orig_hp < 4 and (os.geteuid() == 0 or bool(prefix)):
        if set_nr_hugepages(4, use_sudo=bool(prefix)):
            allocated_hp = True

    print(f"[Exp 3B Step 2] Running 2 MiB huge-page bit-flip recovery PA[12:20] -> PA[0:8]...")
    cmd_s2 = prefix + [str(build_dir / "hash_recovery"), "-c", str(args.core), "-m", "step2"]
    print(f"[CMD] {fmt_cmd(cmd_s2)}", flush=True)
    res_s2 = subprocess.run(cmd_s2, capture_output=True, text=True)
    if allocated_hp:
        set_nr_hugepages(orig_hp, use_sudo=bool(prefix))
    (args.out / "step2.txt").write_text(res_s2.stdout + res_s2.stderr)

    step2_bits = []
    step2_summary = {}
    for line in res_s2.stdout.splitlines():
        tag, _, kv = parse_kv(line)
        if tag == "STEP2_BIT":
            step2_bits.append(kv)
        elif tag == "STEP2_SUMMARY":
            step2_summary = kv

    # 4. Step 3: 1,000 random IPA hash validation (requires pagemap)
    print(f"[Exp 3B Step 3] Validating 12-bit XOR hash across {args.validate_pairs} random IPA pairs...")
    cmd_val = prefix + [str(build_dir / "hash_recovery"), "-c", str(args.core),
                        "-m", "validate", "-n", str(args.validate_pairs)]
    print(f"[CMD] {fmt_cmd(cmd_val)}", flush=True)
    res_val = subprocess.run(cmd_val, capture_output=True, text=True)
    (args.out / "validate.txt").write_text(res_val.stdout + res_val.stderr)
    val_summary = {}
    for line in res_val.stdout.splitlines():
        tag, _, kv = parse_kv(line)
        if tag == "VALIDATE_SUMMARY":
            val_summary = kv

    va_pa_ok = (
        va_pa["pre_cow_same_va_same_pa"]["hits"] >= 24 and
        va_pa["post_cow_same_va_diff_pa"]["hits"] <= 3 and
        va_pa["alias_diff_va_same_pa"]["hits"] >= 24
    )
    has_pred = step1_summary.get("predicted_offset") is not None
    step1_ok = (step1_summary.get("collisions_found") == 1 and
                (step1_summary.get("exact_match") == 1 if has_pred else step1_summary.get("exact_match") == -1))
    step2_ok = (step2_summary.get("status") == "ok" and
                step2_summary.get("bits_matched") == step2_summary.get("bits_tested") and
                step2_summary.get("bits_tested", 0) == 9)
    val_ok = (val_summary.get("status") == "ok" and
              val_summary.get("match_hits", 0) >= int(0.98 * val_summary.get("pairs", 1)) and
              val_summary.get("control_hits", 999) <= int(0.02 * val_summary.get("pairs", 1)))

    # If unprivileged (no sudo), pass based on VA-vs-PA + Step 1 unique collision
    # (and Step 2 if hugepages were available and Step 2 ran).
    if val_summary.get("status") == "no_pagemap":
        step2_req = step2_ok if step2_summary.get("status") == "ok" else True
        passed = va_pa_ok and step1_ok and step2_req
    else:
        passed = va_pa_ok and step1_ok and step2_ok and val_ok

    summary = {
        "experiment": "03_pa_indexing_hash",
        "core": args.core,
        "privileged_pagemap": (val_summary.get("status") == "ok"),
        "va_vs_pa": va_pa,
        "step1_hits": step1_hits,
        "step1_summary": step1_summary,
        "step2_bits": step2_bits,
        "step2_summary": step2_summary,
        "validate_summary": val_summary,
        "passed": passed,
    }
    (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    plot_hash_recovery(va_pa, sweep_csv, step2_bits, val_summary, args.out)

    print("\n=== Experiment 3 Summary ===")
    for k, v in va_pa.items():
        print(f"  VA/PA {k:26s}: {v['hits']:2d}/{v['trials']} (parent_pa={hex(v['parent_pa'])}, child_pa={hex(v['child_pa'])})")
    f_off = step1_summary.get("found_offset")
    p_off = step1_summary.get("predicted_offset")
    f_str = f"0x{f_off:03x}" if isinstance(f_off, int) else "none"
    p_str = f"0x{p_off:03x}" if isinstance(p_off, int) else "none"
    print(f"  Step 1 (4 KB sweep)            : collisions={step1_summary.get('collisions_found')}, "
          f"found={f_str}, predicted={p_str}, "
          f"exact_match={step1_summary.get('exact_match')}")
    print(f"  Step 2 (2 MiB huge-page flips) : status={step2_summary.get('status')}, "
          f"matched={step2_summary.get('bits_matched')}/{step2_summary.get('bits_tested')} PA[12:20] bits")
    print(f"  Step 3 (1000-pair validation)  : status={val_summary.get('status')}, "
          f"match={val_summary.get('match_hits')}/{val_summary.get('pairs')}, "
          f"control={val_summary.get('control_hits')}/{val_summary.get('pairs')}")
    print(f"  PASS: {passed}")
    print(f"  Outputs saved to: {args.out}")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
