# Exp 2: Cache-Residency Trigger & SMT Isolation

Tests which cache-miss levels update the prefetcher and whether prefetcher state is isolated across SMT siblings.

## Build and Run

```bash
make run                # Auto-detect an online SMT sibling pair
make run CORE=1         # Override primary core
```

## Verifying Results

Inspect `results/summary.json` and `results/cache_residency.pdf`:

- Access latency increases monotonically: `L1 < L2 / SMT1 < L3 < DRAM`.
- L1 hits do not trigger prefetching (`~0/25`); L2, SMT1, L3, and DRAM misses trigger (`~25/25`).
- SMT isolation: `same_smt` triggers (`~25/25`), while `cross_smt` does not (`0/25`).
