# Exp 4: Table Organization, LRU Replacement, C1 & C2 Checks

Characterizes 32-set × 3-way table organization (`H(IPA)[4:0]` set index, `H(IPA)[11:5]` tag; 96 entries), LRU replacement, C1 load-target history check, and C2 target-deviation invalidation.

## Build and Run

```bash
make run CORE=8
```

## Verifying Results

Inspect `results/summary.json`, `results/entry_lru.pdf`, and `results/c2_invalidation.pdf`:

- `entry_lru.pdf`: `capacity_3` keeps `load2..4` (`25/25`); `evict_1` evicts `load2` (`0/25`); `touch_load2` promotes `load2` and evicts `load3` (`0/25`).
- `c1_check`: `c1_suppress_alloc` on Zen 3/4 (C1 detects history match and suppresses LRU eviction of `load0`) vs. `lru_direct` on Zen 5 (C1 removed; evicts LRU `load0`).
- `c2_invalidation.pdf`: deviations `<= 3 B` pass / `>= 4 B` invalidate on Zen 3/4 (`<= 7 B` / `>= 8 B` on Zen 5).
- `summary.json`: `num_sets: 32`, `ways: 3`, `total_entries: 96` (`set_index_bits: [0..4]`, `tag_bits: [5..11]`), `replacement_policy: "LRU"`, and all checks `true`.
