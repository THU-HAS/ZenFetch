# Artifact — ZenFetch: Enabling Prefetcher-Based Side-Channel Attack on Modern AMD Zen Chips

This repository contains the artifact for **ZenFetch: Enabling Prefetcher-Based Side-Channel Attack on Modern AMD Zen Chips** (HPCA 2027). It reverse-engineers AMD's physical-address-indexed cross-page stride prefetcher across Zen 3, Zen 4, and Zen 5, implements the **PageSweep** and **Invalidate+Probe** primitives, and evaluates branchless and context-switch sanitizer mitigations.

## Prerequisites

| Requirement | Detail |
| :--- | :--- |
| **Hardware** | Bare-metal AMD Zen 3, Zen 4, or Zen 5 CPU with `RDPRU` and default hardware prefetchers enabled (SMT enabled for Exp 2). |
| **OS** | Linux x86-64 (kernel 5.15+). |
| **Toolchain** | `gcc` and GNU `make`. |
| **Python 3** | Python 3.8+ (`matplotlib` optional, for plotting). |
| **Privileges** | Exps `01`, `02`, `04`–`08` run unprivileged. Exp `03` uses optional `sudo` for `/proc/self/pagemap` and 2 MiB hugepages (Steps 2–3). |

## Directory Structure

| Path | Description |
| :--- | :--- |
| [`01_prefetcher_trigger/`](01_prefetcher_trigger/README.md) | Trigger threshold (`TR = 4`) and multi-line sweep (`T`, `S`) |
| [`02_cache_smt_isolation/`](02_cache_smt_isolation/README.md) | Cache-residency trigger and SMT isolation |
| [`03_pa_indexing_hash/`](03_pa_indexing_hash/README.md) | VA-vs.-PA indexing and 12-bit XOR IPA hash recovery |
| [`04_table_org_replacement/`](04_table_org_replacement/README.md) | 32-set × 3-way LRU organization, C1, and C2 checks |
| [`05_primitives_and_mitigation/`](05_primitives_and_mitigation/README.md) | PageSweep, cross-process Invalidate+Probe, and sanitizer |
| [`06_tlb_and_transient_char/`](06_tlb_and_transient_char/README.md) | DTLB walk, `PROT_NONE` destination/bypass, and speculative trigger |
| [`07_control_flow_and_trace_bench/`](07_control_flow_and_trace_bench/README.md) | Rejection-loop and 6-class workload-trace benchmarks |
| [`08_primitive_pocs/`](08_primitive_pocs/README.md) | Compiled `.text` `if/else` branch probe and `cmov` mitigation |
| [`include/zenfetch.h`](include/zenfetch.h) | Shared `RDPRU` timing, barrier, pagemap, and gadget helpers |
| [`example_results/`](example_results/README.md) | Reference outputs on Zen 3, Zen 4, and Zen 5 |

## Build and Run

```bash
make help                                       # List targets and variables
make all                                        # Build all binaries into each module's build/
make run-nosudo CORE=8                          # Run all modules without sudo
make run-sudo CORE=8 PYTHON=/usr/bin/python3    # Run all modules with sudo (full Exp 3)
make run-01 CORE=8                              # Run one module (run-01..run-08, run-03-sudo)
make distclean                                  # Remove compiled binaries and transient results/
```

Pick an idle core via `mpstat -P ALL 1 1` and pass `CORE=<n>` (plus `EXP2_CORE=<n>` for Exp 2 if needed). Each script echoes `[CMD] ...` before running a binary so individual steps can be repeated directly.

## Verifying Results

`run_all.py` prints a pass/fail summary, writes `results/master_summary.json`, and places per-module JSON, CSV, and plot outputs in each module's `results/` directory. Compare against the reference runs in [`example_results/`](example_results/README.md) or follow the *Verifying Results* section in each module's `README.md`.

## Notes

- If `RDPRU` is unavailable (e.g., inside a VM), compile with `make all EXTRA_CFLAGS="-DZF_USE_RDTSCP"`.
- If Exp 3 Step 2 reports `no_hugepages`, allocate 2 MiB hugepages via `echo 4 | sudo tee /proc/sys/vm/nr_hugepages`.

## License

This project is licensed under the [Apache License 2.0](LICENSE) and is provided for academic research purposes only.
