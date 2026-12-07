# Exp 8: Compiled `.text` `if/else` Branch Probe & `cmov` Mitigation

Applies PageSweep and Invalidate+Probe to a compiler-emitted `.text` `if/else` load where both branches read the same 64-byte cache line and include `LFENCE`, and compares against a branchless `cmov` implementation.

## Build and Run

```bash
make run CORE=8
```

## Verifying Results

Inspect `results/summary.json` and `results/if_branch_poc.pdf`:

- **Flush+Reload baseline:** `50.0%` (same 64-byte cache line).
- **ZenFetch (`if/else`):** `~95–100%` over 64 random bits after blind PageSweep.
- **Branchless `cmov`:** `50.0%` (single unified load IPA).
