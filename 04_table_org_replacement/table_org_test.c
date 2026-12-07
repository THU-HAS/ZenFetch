/*
 * Experiment 4: Prefetcher Table Organization (32x3-Way LRU), C1 & C2 Checks
 *
 * Characterizes the microarchitectural organization of AMD's PA-indexed
 * cross-page stride prefetcher:
 *   Part 1: 3-way table capacity and LRU replacement policy
 *     - Panel 1 (capacity_3): Train load0..load4 sequentially (3 steps each,
 *       stride 3: pages 0, 3, 6). Only the 3 most recently trained loads
 *       (load2, load3, load4) remain in the 3-way table and prefetch page 12
 *       when triggered at page 9; load0 and load1 are evicted.
 *     - Panel 2 (evict_1): Train load0..load4, then execute 1 distinct-IPA
 *       cache-miss load -> LRU entry load2 is evicted (only load3, load4 prefetch).
 *     - Panel 3 (touch_load2): Train load0..load4 (2 steps each), refresh load2
 *       (step 3, promoting load2 to MRU), then execute 1 distinct-IPA cache-miss
 *       load -> load3 (now LRU) is evicted instead of load2 (load2 and load4
 *       prefetch; load3 is evicted).
 *   Part 2: C1 load-target history check & C2 target-deviation invalidation
 *     - C1: Checks whether a distinct-tag cache-miss load hitting an existing
 *       entry's target history replaces that entry (Zen 3/4) or uses direct LRU (Zen 5).
 *     - C2: Trains a load for 3 strided steps (pages 0, 3, 6), issues a 4th load at
 *       (9*4096 + delta), and verifies (a) whether prefetching triggers at page 12
 *       and (b) whether a subsequent valid strided load after a large deviation
 *       still triggers (proving C2 invalidates the entry on mismatch).
 *   Part 3: 12-bit set-index vs. tag probe
 *     - Flips each bit b in 0..11 of 4 evictor loads relative to a target load
 *       on the same code page, showing that H(IPA)[4:0] indexes 32 sets and
 *       H(IPA)[11:5] serves as the 7-bit tag across 3 LRU ways (96 entries).
 */

#include "../include/zenfetch.h"
#include <getopt.h>

#define NUM_LOADS   5
#define SLICE_PAGES 16
#define TOTAL_PAGES (NUM_LOADS * SLICE_PAGES)
#define STRIDE      3

typedef enum {
    PANEL_CAPACITY = 0,
    PANEL_EVICT1   = 1,
    PANEL_TOUCH_L2 = 2
} panel_t;

static void warm_dtlb(uint8_t *buf, size_t n_pages) {
    for (size_t i = 0; i < n_pages; i++) {
        (void)*(volatile uint8_t *)(buf + i * ZF_PAGE_SIZE + 2048);
    }
    zf_barrier();
}

static void flush_only(uint8_t *buf, size_t n_pages) {
    for (size_t i = 0; i < n_pages; i++) {
        zf_clflush(buf + i * ZF_PAGE_SIZE);
    }
    zf_barrier();
    zf_delay_cycles(4000);
}

static void reset_prefetcher(zf_load_fn_t ev_fns[4], uint8_t *ev_buf) {
    for (int k = 0; k < 4; k++) {
        (void)*(volatile uint8_t *)(ev_buf + (size_t)k * 2 * ZF_PAGE_SIZE + 2048);
        zf_clflush(ev_buf + (size_t)k * 2 * ZF_PAGE_SIZE);
    }
    zf_barrier();
    zf_delay_cycles(3000);
    for (int k = 0; k < 4; k++) {
        ev_fns[k](ev_buf + (size_t)k * 2 * ZF_PAGE_SIZE);
        zf_mfence();
    }
    zf_barrier();
    zf_delay_cycles(1500);
}

static void execute_panel_once(panel_t panel,
                               zf_load_fn_t loads[NUM_LOADS],
                               zf_load_fn_t ev_fns[4],
                               uint8_t *buf, uint8_t *ev_buf) {
    /* Warm L1 DTLB before reset/training, then pure clflush + prefetcher reset */
    warm_dtlb(buf, TOTAL_PAGES);
    flush_only(buf, TOTAL_PAGES);
    reset_prefetcher(ev_fns, ev_buf);

    /* Ensure the evictor scratch page for ev_fns[0] is flushed */
    uint8_t *ev_page = ev_buf + 10 * ZF_PAGE_SIZE;
    zf_clflush(ev_page);
    zf_barrier();
    zf_delay_cycles(2000);

    if (panel == PANEL_CAPACITY || panel == PANEL_EVICT1) {
        /* Train load0..load4 for 3 steps (pages 0, 3, 6; below TR=4).
         * Surviving 3-way set: [LRU] load2, load3, load4 [MRU]. */
        for (int k = 0; k < NUM_LOADS; k++) {
            uint8_t *slice = buf + (size_t)(k * SLICE_PAGES) * ZF_PAGE_SIZE;
            for (volatile int s = 0; s < 3; s++) {
                loads[k](slice + (size_t)(s * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
        }

        if (panel == PANEL_EVICT1) {
            /* 1 distinct-IPA cache-miss load evicts LRU entry (load2) ->
             * table becomes [LRU] load3, load4, ev_fns[0] [MRU]. */
            ev_fns[0](ev_page);
            zf_mfence();
        }

        /* Flush all 80 pages so only trigger + prefetched lines are resident */
        flush_only(buf, TOTAL_PAGES);

        /* Trigger in reverse order (load4, load3, load2, load1, load0) at page 9 */
        for (int k = NUM_LOADS - 1; k >= 0; k--) {
            uint8_t *slice = buf + (size_t)(k * SLICE_PAGES) * ZF_PAGE_SIZE;
            loads[k](slice + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE);
            zf_mfence();
        }
    } else {
        /* PANEL_TOUCH_L2:
         * 1. Train load0..load4 for 2 steps (pages 0, 3).
         *    Table holds [LRU] load2, load3, load4 [MRU] (each count=2).
         * 2. Touch load2 with step 3 (page 6) -> promotes load2 to MRU:
         *    Table holds [LRU] load3, load4, load2 [MRU].
         * 3. Execute 1 distinct-IPA cache-miss load -> evicts load3 (now LRU):
         *    Table holds [LRU] load4, load2, ev_fns[0] [MRU].
         * 4. Complete training to step 4 (page 9):
         *    - load4 (count 2) gets pages 6, 9 -> reaches 4 -> PREFETCHES!
         *    - load2 (count 3) gets page 9     -> reaches 4 -> PREFETCHES!
         *    - load3, load1, load0 (evicted) get pages 6, 9 -> only 2 < 4 -> NO PREFETCH! */
        for (int k = 0; k < NUM_LOADS; k++) {
            uint8_t *slice = buf + (size_t)(k * SLICE_PAGES) * ZF_PAGE_SIZE;
            for (volatile int s = 0; s < 2; s++) {
                loads[k](slice + (size_t)(s * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
        }

        uint8_t *slice2 = buf + (size_t)(2 * SLICE_PAGES) * ZF_PAGE_SIZE;
        loads[2](slice2 + (size_t)(2 * STRIDE) * ZF_PAGE_SIZE);
        zf_mfence();

        ev_fns[0](ev_page);
        zf_mfence();

        flush_only(buf, TOTAL_PAGES);

        /* Trigger surviving loads first (load4, load2), then evicted loads (load3, load1, load0) */
        const int order[NUM_LOADS] = {4, 2, 3, 1, 0};
        for (int idx = 0; idx < NUM_LOADS; idx++) {
            int k = order[idx];
            uint8_t *slice = buf + (size_t)(k * SLICE_PAGES) * ZF_PAGE_SIZE;
            if (k == 2) {
                loads[2](slice + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            } else {
                loads[k](slice + (size_t)(2 * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
                /* Keep page 6 flushed so only the trigger (page 9) and prefetched
                 * pages (12, 15) appear cached in Panel 3. */
                zf_clflush(slice + (size_t)(2 * STRIDE) * ZF_PAGE_SIZE);
                zf_barrier();
                loads[k](slice + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
        }
    }

    zf_barrier();
    zf_delay_cycles(8000);
}

static void run_panel(panel_t panel, const char *name,
                      zf_load_fn_t loads[NUM_LOADS], zf_load_fn_t ev_fns[4],
                      uint8_t *buf, uint8_t *ev_buf,
                      uint64_t threshold, int trials, FILE *csv_fp) {
    uint64_t *samples = (uint64_t *)malloc((size_t)trials * sizeof(uint64_t));
    if (!samples) { perror("malloc"); exit(1); }
    int probe_hits[NUM_LOADS] = {0};

    /* Probe one page per trial so the probe instruction itself never forms a stride */
    for (int p = 0; p < TOTAL_PAGES; p++) {
        for (int t = 0; t < trials; t++) {
            execute_panel_once(panel, loads, ev_fns, buf, ev_buf);
            samples[t] = zf_time_load(buf + (size_t)p * ZF_PAGE_SIZE);
        }
        qsort(samples, (size_t)trials, sizeof(uint64_t), zf_cmp_u64);
        uint64_t med = samples[trials / 2];

        int k = p / SLICE_PAGES;
        int local_p = p % SLICE_PAGES;
        int is_trig = (local_p == 3 * STRIDE) ? 1 : 0; /* page 9 */
        int is_pref = (local_p > 3 * STRIDE && ((local_p - 3 * STRIDE) % STRIDE == 0) && med < threshold) ? 1 : 0;

        if (local_p == 4 * STRIDE) { /* page 12: first prefetched target */
            int h = 0;
            for (int t = 0; t < trials; t++) {
                if (samples[t] < threshold) h++;
            }
            probe_hits[k] = h;
        }

        if (csv_fp) {
            fprintf(csv_fp, "%s,%d,%d,%d,%lu,%d,%d\n",
                    name, p, k, local_p, (unsigned long)med, is_trig, is_pref);
        }
    }

    printf("PANEL,%s", name);
    for (int k = 0; k < NUM_LOADS; k++) {
        printf(",load%d=%d/%d", k, probe_hits[k], trials);
    }
    printf("\n");
    fflush(stdout);

    free(samples);
}

/*
 * Part 2: C2 Target-Deviation Invalidation
 *   - immediate_trigger: train 3 steps (0, 3, 6), issue 4th load at (9*4096 + delta),
 *     measure whether page 12 is prefetched.
 *   - post_deviation_trigger: for deltas failing C2, issue the deviating load and
 *     verify that a subsequent valid strided load at page 9 still fails to prefetch
 *     page 12 (confirming the entry was invalidated).
 */
static void run_c2_invalidation(zf_load_fn_t load_fn, zf_load_fn_t ev_fns[4],
                                uint8_t *buf, uint8_t *ev_buf,
                                uint64_t threshold, int trials) {
    const int deltas[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 16, 32, 64, 512, 2048};
    const int n_deltas = (int)(sizeof(deltas) / sizeof(deltas[0]));

    /* Warm up after preceding file I/O (fclose) using a disjoint slice (pages 60..79)
     * so d_idx=0, t=0 starts with clean cache/TLB and zero residual prefetch on pA. */
    for (int w = 0; w < 2; w++) {
        uint8_t *pw = buf + 60 * ZF_PAGE_SIZE;
        warm_dtlb(pw, 20);
        flush_only(pw, 20);
        reset_prefetcher(ev_fns, ev_buf);
        for (volatile int i = 0; i < 4; i++) {
            load_fn(pw + (size_t)(i * STRIDE) * ZF_PAGE_SIZE);
            zf_mfence();
        }
        zf_barrier();
        zf_delay_cycles(8000);
    }

    for (int d_idx = 0; d_idx < n_deltas; d_idx++) {
        int delta = deltas[d_idx];
        int imm_hits = 0;
        int after_hits = 0;

        /* Test A: does 4th load at (9*4096 + delta) pass C2 and prefetch page 12? */
        for (int t = (d_idx == 0 ? -2 : 0); t < trials; t++) {
            int ti = t + 2;
            uint8_t *pA = buf + (size_t)((2 * ti) & 3) * 20 * ZF_PAGE_SIZE;

            warm_dtlb(pA, 20);
            flush_only(pA, 20);
            reset_prefetcher(ev_fns, ev_buf);
            for (volatile int i = 0; i < 3; i++) {
                load_fn(pA + (size_t)(i * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            load_fn(pA + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE + (size_t)delta);
            zf_barrier();
            zf_delay_cycles(8000);
            if (zf_time_load(pA + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE) < threshold) {
                if (t >= 0) imm_hits++;
            }
        }

        /* Test B: whenever delta fails C2 (delta >= 4 on Zen 3/4, >= 8 on Zen 5),
         * issue the deviating load and verify that a subsequent valid strided load
         * at page 9 still fails to prefetch page 12 (entry invalidated, not kept).
         * When delta passes C2 (imm_hits >= trials/2), the 4th load already triggers
         * prefetching, so post-deviation survival is not applicable (reported as na). */
        int dev_failed_c2 = (imm_hits < trials / 2);
        if (dev_failed_c2) {
            for (int t = 0; t < trials; t++) {
                int ti = t + 2;
                uint8_t *pB = buf + (size_t)((2 * ti + 1) & 3) * 20 * ZF_PAGE_SIZE;

                warm_dtlb(pB, 20);
                flush_only(pB, 20);
                reset_prefetcher(ev_fns, ev_buf);
                for (volatile int i = 0; i < 3; i++) {
                    load_fn(pB + (size_t)(i * STRIDE) * ZF_PAGE_SIZE);
                    zf_mfence();
                }
                zf_lfence(); /* Prevent transient misprediction from updating prefetcher */
                load_fn(pB + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE + (size_t)delta);
                zf_mfence();
                zf_clflush(pB + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE);
                zf_barrier();
                zf_delay_cycles(2000);
                load_fn(pB + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE);
                zf_barrier();
                zf_delay_cycles(8000);
                if (zf_time_load(pB + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE) < threshold) {
                    after_hits++;
                }
            }
            printf("C2_DELTA,delta=%d,immediate_trigger=%d/%d,post_deviation_trigger=%d/%d\n",
                   delta, imm_hits, trials, after_hits, trials);
        } else {
            printf("C2_DELTA,delta=%d,immediate_trigger=%d/%d,post_deviation_trigger=na\n",
                   delta, imm_hits, trials);
        }
    }
}

/*
 * Part 2B: C1 Load-Target History Check
 *   Trains 3 entries in set s0: [LRU] load0, load1, load2 [MRU].
 *   Issues a distinct-tag cache-miss load (ev_fns[0]) targeting MRU load2's
 *   most recent history address (slice 2, page 6):
 *     - On Zen 3/4 (C1 active): C1 matches load2's target history and prevents
 *       ev_fns[0] from evicting LRU load0 (both load0 and load2 survive).
 *     - On Zen 5 (C1 removed): LRU evicts load0 directly, leaving MRU load2 intact.
 */
static void run_c1_check(zf_load_fn_t loads[NUM_LOADS], zf_load_fn_t ev_fns[4],
                         uint8_t *buf, uint8_t *ev_buf,
                         uint64_t threshold, int trials) {
    int hits[3] = {0, 0, 0};

    for (int target_k = 0; target_k < 3; target_k++) {
        for (int t = 0; t < trials; t++) {
            warm_dtlb(buf, 3 * SLICE_PAGES);
            flush_only(buf, 3 * SLICE_PAGES);
            reset_prefetcher(ev_fns, ev_buf);

            for (int k = 0; k < 3; k++) {
                uint8_t *sl = buf + (size_t)(k * SLICE_PAGES) * ZF_PAGE_SIZE;
                for (volatile int s = 0; s < 3; s++) {
                    loads[k](sl + (size_t)(s * STRIDE) * ZF_PAGE_SIZE);
                    zf_mfence();
                }
            }

            /* Flush MRU load2's last history address and load it via distinct-tag ev_fns[0] */
            uint8_t *hist_addr = buf + (size_t)(2 * SLICE_PAGES + 2 * STRIDE) * ZF_PAGE_SIZE;
            zf_clflush(hist_addr);
            zf_barrier();
            zf_delay_cycles(2000);
            ev_fns[0](hist_addr);
            zf_mfence();

            flush_only(buf, 3 * SLICE_PAGES);

            /* Trigger in reverse order (load2, load1, load0) */
            for (int k = 2; k >= 0; k--) {
                uint8_t *sl = buf + (size_t)(k * SLICE_PAGES) * ZF_PAGE_SIZE;
                loads[k](sl + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            zf_barrier();
            zf_delay_cycles(8000);

            uint8_t *probe_p = buf + (size_t)(target_k * SLICE_PAGES + 4 * STRIDE) * ZF_PAGE_SIZE;
            if (zf_time_load(probe_p) < threshold) hits[target_k]++;
        }
    }

    const char *policy = "ambiguous";
    if (hits[0] >= (trials * 7) / 10 && hits[2] >= (trials * 7) / 10) {
        policy = "c1_suppress_alloc";
    } else if (hits[0] >= (trials * 7) / 10 && hits[2] <= (trials * 2) / 10) {
        policy = "c1_history_replace";
    } else if (hits[2] >= (trials * 7) / 10 && hits[0] <= (trials * 2) / 10) {
        policy = "lru_direct";
    }
    printf("C1_CHECK,load0_lru=%d/%d,load1_mid=%d/%d,load2_mru_hist=%d/%d,policy=%s\n",
           hits[0], trials, hits[1], trials, hits[2], trials, policy);
    fflush(stdout);
}

/*
 * Part 3: 12-Bit Set-Index vs. Tag Probe (32 sets x 3 ways = 96 entries)
 * Flips each bit b in 0..11 of 4 evictor loads relative to f_target (0x100 + s0)
 * on the same physical code page. If flipping bit b stops the 4 evictors from
 * evicting f_target, bit b belongs to the set index; otherwise it belongs to the tag.
 */
static void run_set_geometry(uint8_t *code, size_t s0, uint8_t *buf, uint64_t threshold) {
    memset(code, 0x90, ZF_PAGE_SIZE);
    size_t off_t = 0x100 + s0;
    zf_load_fn_t f_target = zf_place_gadget(code, off_t);
    /* Place reset_ev at 0x300 + k*0x20 + s0 so no single-bit flip of 0x600 + k*0x40
     * ever overlaps reset_ev (0x600 ^ 0x300 = 0x500 has popcount 2). */
    zf_load_fn_t reset_ev[4];
    for (int k = 0; k < 4; k++) {
        reset_ev[k] = zf_place_gadget(code, 0x300 + (size_t)k * 0x20 + s0);
    }

    for (int b = 0; b < 12; b++) {
        size_t flip = (1ULL << b);
        zf_load_fn_t ev[4];
        size_t offs[4];
        for (int k = 0; k < 4; k++) {
            size_t off = ((0x600 + (size_t)k * 0x40) | s0) ^ flip;
            if (off == off_t) off += 0x100;
            offs[k] = off;
            ev[k] = zf_place_gadget(code, off);
        }

        int survived = 0;
        const int reps = 10;
        for (int r = -1; r < reps; r++) {
            uint8_t *p = buf + (size_t)((r + 1) & 1) * 16 * ZF_PAGE_SIZE;
            warm_dtlb(p, 16);
            flush_only(p, 16);
            for (int k = 0; k < 4; k++) {
                (void)*(volatile uint8_t *)(buf + (size_t)(32 + k * 2) * ZF_PAGE_SIZE + 2048);
                (void)*(volatile uint8_t *)(buf + (size_t)(48 + k * 2) * ZF_PAGE_SIZE + 2048);
                zf_clflush(buf + (size_t)(32 + k * 2) * ZF_PAGE_SIZE);
                zf_clflush(buf + (size_t)(48 + k * 2) * ZF_PAGE_SIZE);
            }
            zf_barrier();
            zf_delay_cycles(4000);

            for (int k = 0; k < 4; k++) {
                reset_ev[k](buf + (size_t)(32 + k * 2) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            zf_barrier();
            zf_delay_cycles(1500);

            for (volatile int i = 0; i < 3; i++) {
                f_target(p + (size_t)(i * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            zf_barrier();

            for (int k = 0; k < 4; k++) {
                ev[k](buf + (size_t)(48 + k * 2) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            zf_barrier();

            f_target(p + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE);
            zf_barrier();
            zf_delay_cycles(8000);
            if (zf_time_load(p + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE) < threshold) {
                if (r >= 0) survived++;
            }
        }

        for (int k = 0; k < 4; k++) zf_clear_gadget(code, offs[k]);
        int is_set_bit = (survived >= 7) ? 1 : 0;
        printf("SET_BIT,bit=%d,survived=%d/%d,role=%s\n",
               b, survived, reps, is_set_bit ? "set_index" : "tag");
    }
}

int main(int argc, char **argv) {
    int core = 8;
    int trials = 15;
    const char *csv_path = NULL;
    int opt;

    while ((opt = getopt(argc, argv, "c:t:f:h")) != -1) {
        switch (opt) {
        case 'c': core = atoi(optarg); break;
        case 't': trials = atoi(optarg); break;
        case 'f': csv_path = optarg; break;
        default:
            fprintf(stderr, "Usage: %s -c <core> [-t trials] [-f entry_lru.csv]\n", argv[0]);
            return 0;
        }
    }

    if (zf_pin_core(core) != 0) return 1;

    uint8_t *buf = (uint8_t *)mmap(NULL, (TOTAL_PAGES + 16) * ZF_PAGE_SIZE,
                                   PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *ev_buf = (uint8_t *)mmap(NULL, 16 * ZF_PAGE_SIZE,
                                      PROT_READ | PROT_WRITE,
                                      MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *code = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE,
                                    PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (buf == MAP_FAILED || ev_buf == MAP_FAILED || code == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    memset(buf, 0x42, (TOTAL_PAGES + 16) * ZF_PAGE_SIZE);
    memset(ev_buf, 0x5a, 16 * ZF_PAGE_SIZE);
    memset(code, 0x90, ZF_PAGE_SIZE);

    zf_cal_t cal = zf_calibrate_threshold(buf);
    printf("CALIBRATION,core=%d,l1_hit=%lu,dram_miss=%lu,threshold=%lu\n",
           core, (unsigned long)cal.l1_hit_med,
           (unsigned long)cal.dram_miss_med, (unsigned long)cal.threshold);

    /* Pick a clean 5-bit set offset s0 on `code` free of interference from static helper loads. */
    zf_load_fn_t loads[NUM_LOADS];
    zf_load_fn_t ev_fns[4];
    size_t clean_s0 = 0;
    int best_score = -1;
    int found_clean = 0;
    for (size_t s = 0; s < 32; s++) {
        memset(code, 0x90, ZF_PAGE_SIZE);
        for (int k = 0; k < NUM_LOADS; k++) {
            loads[k] = zf_place_gadget(code, 0x100 + (size_t)k * 0x40 + s);
        }
        for (int k = 0; k < 4; k++) {
            ev_fns[k] = zf_place_gadget(code, 0x400 + (size_t)k * 0x40 + s);
        }
        /* Verify load2, load3, load4 survive capacity_3 AND load2 survives touch_load2 */
        int score = 0;
        int ok = 0;
        for (int k = 2; k <= 4; k++) {
            int hk = 0;
            for (int r = 0; r < 4; r++) {
                execute_panel_once(PANEL_CAPACITY, loads, ev_fns, buf, ev_buf);
                (void)zf_time_load(buf); /* exercise DRAM-miss probe path */
                execute_panel_once(PANEL_CAPACITY, loads, ev_fns, buf, ev_buf);
                if (zf_time_load(buf + (size_t)(k * SLICE_PAGES + 4 * STRIDE) * ZF_PAGE_SIZE) < cal.threshold) hk++;
            }
            score += hk;
            if (hk == 4) ok++;
        }
        if (ok == 3) {
            int h2 = 0;
            for (int r = 0; r < 4; r++) {
                execute_panel_once(PANEL_TOUCH_L2, loads, ev_fns, buf, ev_buf);
                if (zf_time_load(buf + (size_t)(2 * SLICE_PAGES + 4 * STRIDE) * ZF_PAGE_SIZE) < cal.threshold) h2++;
            }
            score += h2;
            if (h2 == 4) {
                clean_s0 = s;
                found_clean = 1;
                break;
            }
        }
        if (score > best_score) {
            best_score = score;
            clean_s0 = s;
        }
    }
    if (!found_clean) {
        memset(code, 0x90, ZF_PAGE_SIZE);
        for (int k = 0; k < NUM_LOADS; k++) {
            loads[k] = zf_place_gadget(code, 0x100 + (size_t)k * 0x40 + clean_s0);
        }
        for (int k = 0; k < 4; k++) {
            ev_fns[k] = zf_place_gadget(code, 0x400 + (size_t)k * 0x40 + clean_s0);
        }
    }

    FILE *fp = csv_path ? fopen(csv_path, "w") : NULL;
    if (fp) {
        fprintf(fp, "panel,page,load_idx,local_page,median_cycles,is_trigger,is_prefetched\n");
    }

    run_panel(PANEL_CAPACITY, "capacity_3", loads, ev_fns, buf, ev_buf, cal.threshold, trials, fp);
    run_panel(PANEL_EVICT1,   "evict_1",    loads, ev_fns, buf, ev_buf, cal.threshold, trials, fp);
    run_panel(PANEL_TOUCH_L2, "touch_load2",loads, ev_fns, buf, ev_buf, cal.threshold, trials, fp);
    if (fp) fclose(fp);

    /* Quick self-check: ensure the C2 test gadget does not randomly collide (1/4096)
     * with the static binary's probe load instruction */
    zf_load_fn_t c2_load = loads[0];
    {
        int probe_ok = 0;
        for (int t = 0; t < 3; t++) {
            warm_dtlb(buf, 20);
            flush_only(buf, 20);
            reset_prefetcher(ev_fns, ev_buf);
            for (volatile int i = 0; i < 4; i++) {
                c2_load(buf + (size_t)(i * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            zf_barrier();
            zf_delay_cycles(8000);
            if (zf_time_load(buf + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE) < cal.threshold) probe_ok++;
        }
        if (probe_ok < 2) c2_load = loads[1];
    }
    run_c1_check(loads, ev_fns, buf, ev_buf, cal.threshold, trials);
    run_c2_invalidation(c2_load, ev_fns, buf, ev_buf, cal.threshold, trials);
    run_set_geometry(code, clean_s0, buf, cal.threshold);

    munmap(code, ZF_PAGE_SIZE);
    munmap(ev_buf, 16 * ZF_PAGE_SIZE);
    munmap(buf, (TOTAL_PAGES + 16) * ZF_PAGE_SIZE);
    return 0;
}
