#!/usr/bin/env python3
"""
ZenFetch (HPCA 2027) — Unified Artifact Evaluation Runner

Builds and runs all 8 modular microarchitectural reverse-engineering,
attack-primitive, and mitigation-evaluation experiments on an AMD Zen 3/4/5
Linux host, collecting structured JSON summaries and publication plots.
"""

import argparse
import json
import os
import platform
import shlex
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent

EXPERIMENTS = [
    ("01_prefetcher_trigger", "Exp 1: Trigger Threshold (TR=4) & Multi-Line Sweep"),
    ("02_cache_smt_isolation", "Exp 2: Cache Residency & SMT Isolation"),
    ("03_pa_indexing_hash", "Exp 3: VA-vs.-PA & 12-bit XOR IPA Hash Recovery"),
    ("04_table_org_replacement", "Exp 4: 32x3-Way LRU Table, C1 & C2 Checks"),
    ("05_primitives_and_mitigation", "Exp 5: PageSweep, Cross-Process Invalidate+Probe & Sanitizer"),
    ("06_tlb_and_transient_char", "Exp 6: DTLB Walk, Page Permissions, TLB Check Bypass & Speculative Trigger"),
    ("07_control_flow_and_trace_bench", "Exp 7: Proof-of-Concept Rejection-Loop & Trace Classification"),
    ("08_primitive_pocs", "Exp 8: Compiled .text if/else Branch Probe & cmov Mitigation"),
]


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


def detect_cpu_info():
    info = {
        "hostname": platform.node(),
        "kernel": platform.release(),
        "arch": platform.machine(),
        "cpu_model": "unknown",
    }
    try:
        with open("/proc/cpuinfo", "r") as f:
            for line in f:
                if line.startswith("model name"):
                    info["cpu_model"] = line.split(":", 1)[1].strip()
                    break
    except OSError:
        pass
    return info


def main():
    ap = argparse.ArgumentParser(description="ZenFetch (HPCA 2027) Unified AE Runner")
    ap.add_argument("-c", "--core", type=int, default=8,
                    help="Primary physical CPU core for all experiments (default: 8)")
    ap.add_argument("--exp2-core", type=int, default=None,
                    help="Optional override core for Exp 2 (must have an online SMT sibling; default: --core)")
    ap.add_argument("--no-sudo", action="store_true",
                    help="Skip privileged pagemap/hugepage checks in Exp 3")
    ap.add_argument("--only", nargs="+", choices=[e[0] for e in EXPERIMENTS], default=None,
                    help="Run only the specified experiment directory(ies)")
    args = ap.parse_args()

    selected = set(args.only) if args.only else {e[0] for e in EXPERIMENTS}
    cpu_info = detect_cpu_info()

    print("=" * 78)
    print("  ZenFetch (HPCA 2027) — Artifact Evaluation Suite")
    print(f"  CPU    : {cpu_info['cpu_model']}")
    print(f"  Kernel : {cpu_info['kernel']} ({cpu_info['arch']})")
    print(f"  Python : {sys.executable}")
    exp2_core = args.exp2_core if args.exp2_core is not None else args.core
    print(f"  Core   : {args.core} (Exp 2 core: {exp2_core})")
    print("=" * 78)

    t_all = time.monotonic()
    scorecard = []
    all_passed = True

    for exp_dir, desc in EXPERIMENTS:
        if exp_dir not in selected:
            continue
        print(f"\n>>> [{exp_dir}] {desc}")
        script = ROOT / exp_dir / "run.py"
        cmd = [sys.executable, str(script)]

        if exp_dir == "02_cache_smt_isolation":
            cmd += ["-c", str(exp2_core)]
        elif exp_dir == "03_pa_indexing_hash":
            cmd += ["-c", str(args.core)]
            if args.no_sudo:
                cmd += ["--no-sudo"]
        else:
            cmd += ["-c", str(args.core)]

        print(f"[CMD] {fmt_cmd(cmd)}", flush=True)
        t0 = time.monotonic()
        proc = subprocess.run(cmd)
        elapsed = time.monotonic() - t0

        summary_file = ROOT / exp_dir / "results" / "summary.json"
        summary_data = {}
        passed = False
        if summary_file.exists():
            with open(summary_file, "r") as f:
                summary_data = json.load(f)
            passed = bool(summary_data.get("passed", False)) and (proc.returncode == 0)
        else:
            passed = (proc.returncode == 0)

        if not passed:
            all_passed = False

        scorecard.append({
            "experiment": exp_dir,
            "description": desc,
            "returncode": proc.returncode,
            "passed": passed,
            "elapsed_sec": round(elapsed, 2),
            "summary_path": str(summary_file.relative_to(ROOT)),
        })

    total_elapsed = round(time.monotonic() - t_all, 2)
    out_dir = ROOT / "results"
    out_dir.mkdir(parents=True, exist_ok=True)
    master = {
        "artifact": "ZenFetch (HPCA 2027)",
        "system": cpu_info,
        "core": args.core,
        "total_elapsed_sec": total_elapsed,
        "all_passed": all_passed,
        "experiments": scorecard,
    }
    master_path = out_dir / "master_summary.json"
    with open(master_path, "w") as f:
        json.dump(master, f, indent=2)

    print("\n" + "=" * 78)
    print("  ZenFetch Artifact Evaluation Scorecard")
    print("=" * 78)
    for row in scorecard:
        status = "PASS" if row["passed"] else "FAIL"
        print(f"  [{status}] {row['experiment']:30s} ({row['elapsed_sec']:5.1f}s)  {row['description']}")
    print("-" * 78)
    print(f"  Overall: {'ALL PASSED' if all_passed else 'SOME FAILED'}  (total {total_elapsed:.1f}s)")
    print(f"  Master summary: {master_path}")
    print("=" * 78)
    sys.exit(0 if all_passed else 1)


if __name__ == "__main__":
    main()
