# Exp 3: PA Indexing & 12-Bit XOR IPA Hash Recovery

Verifies physical-address indexing and recovers the 12-bit XOR IPA hash via 4 KB sweeps, 2 MiB huge-page bit flips, and 1,000-pair validation.

## Build and Run

```bash
make run-nosudo CORE=8  # VA-vs.-PA (3A) and 4 KB sweep (Step 1)
make run-sudo CORE=8    # Adds 2 MiB huge-page flips (Step 2) and pagemap validation (Step 3)
```

## Verifying Results

Inspect `results/summary.json` and `results/hash_recovery.pdf`:

- **VA vs. PA:** `pre_cow` and `alias` trigger (`~25–30/30`); `post_cow` drops to `0/30`.
- **Step 1:** `collisions_found == 1` (`exact_match == 1` with `sudo`, `-1` without pagemap).
- **Step 2 (`sudo`):** `9/9` bits (`PA[12:20] -> PA[0:8]`) match the XOR diagonal.
- **Step 3 (`sudo`):** `1000/1000` matches vs. `0/1000` control.
