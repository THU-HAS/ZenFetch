/*
 * Experiment 6: TLB Residency, Page-Permission Boundary, TLB Check Bypass
 *               & Speculative Trigger Characterization
 *
 * Characterizes two hardware properties of AMD's PA-indexed cross-page stride
 * prefetcher:
 *
 *   Part A — DTLB Residency & Destination-Page Permissions:
 *     1. Warm_DTLB_RW    : Target page 12 is RW and resident in L1 DTLB -> EXPECT HIT (~100%)
 *     2. Cold_DTLB_RW    : Target page 12 is RW but evicted from L1/L2 DTLB before training
 *                          -> confirms cross-page prefetching triggers hardware page-table walks
 *     3. Prot_None_Target: Destination page 12 is marked PROT_NONE via mprotect() during an
 *                          architectural trigger on RW page 9, then restored RW before probing
 *                          -> verifies prefetches into a PROT_NONE destination page are suppressed (0%)
 *
 *   Part B — Speculative Trigger & Trigger-Page TLB Check Bypass:
 *     Tests whether a speculatively executed (and subsequently squashed) 4th strided
 *     load inside a mispredicted conditional branch still triggers the PA-indexed
 *     prefetcher — including when the transiently accessed triggering page (page 9)
 *     itself is marked PROT_NONE — and verifies that LFENCE blocks transient triggering:
 *     1. Arch_Taken           : Branch taken (*cond == 1) on RW page 9 -> triggers (~100%)
 *     2. Spec_Mispred         : Mispredicted transient load on RW page 9 -> triggers (~85-100%)
 *     3. Spec_ProtNone_Bypass : Triggering page 9 is PROT_NONE (architectural load would fault),
 *                               destination page 12 is RW; suppressed transient load to page 9
 *                               bypasses the TLB permission check and prefetches page 12 (~85-100%)
 *     4. Spec_Fenced          : Same mispredicted call with LFENCE inside branch -> blocked (0%)
 */

#include "../include/zenfetch.h"
#include <getopt.h>

#define STRIDE 3
#define TLB_THRASH_PAGES 4096 /* 16 MiB > L1+L2 DTLB capacity */

static void thrash_dtlb(uint8_t *thrash_buf) {
    uint64_t acc = 0;
    for (size_t i = 0; i < TLB_THRASH_PAGES; i++) {
        acc += thrash_buf[i * ZF_PAGE_SIZE];
    }
    asm volatile("" :: "r"(acc) : "memory");
    zf_barrier();
}

static void reset_set(zf_load_fn_t ev_fns[4], uint8_t *ev_data) {
    for (int k = 0; k < 4; k++) {
        zf_clflush(ev_data + (size_t)k * 2 * ZF_PAGE_SIZE);
    }
    zf_barrier();
    zf_delay_cycles(3000);
    for (int k = 0; k < 4; k++) {
        ev_fns[k](ev_data + (size_t)k * 2 * ZF_PAGE_SIZE);
        zf_mfence();
    }
    zf_barrier();
    zf_delay_cycles(1500);
}

/* Part A: TLB Residency & Page-Permission Boundary */
static void run_tlb_and_perm(zf_load_fn_t load_fn, zf_load_fn_t ev_fns[4],
                             uint8_t *buf, uint8_t *ev_data, uint8_t *thrash_buf,
                             uint64_t threshold, int trials) {
    const char *names[3] = {"Warm_DTLB_RW", "Cold_DTLB_RW", "Prot_None_Target"};

    for (int mode = 0; mode < 3; mode++) {
        int hits = 0;
        uint64_t *lats = (uint64_t *)malloc((size_t)trials * sizeof(uint64_t));
        if (!lats) { perror("malloc"); exit(1); }

        for (int t = 0; t < trials; t++) {
            uint8_t *p = buf + (size_t)(t & 1) * 16 * ZF_PAGE_SIZE;

            if (mode == 0) {
                /* Warm L1 DTLB on all 16 pages (including target page 12) */
                for (int i = 0; i < 16; i++) {
                    (void)*(volatile uint8_t *)(p + (size_t)i * ZF_PAGE_SIZE + 2048);
                    zf_clflush(p + (size_t)i * ZF_PAGE_SIZE);
                }
            } else if (mode == 1) {
                /* Flush all 16 pages, then thrash L1+L2 DTLB so page 12 is cold in DTLB */
                for (int i = 0; i < 16; i++) {
                    zf_clflush(p + (size_t)i * ZF_PAGE_SIZE);
                }
                thrash_dtlb(thrash_buf);
                /* Warm ONLY the training/trigger pages (0, 3, 6, 9), leaving page 12 cold */
                for (int i = 0; i < 4; i++) {
                    (void)*(volatile uint8_t *)(p + (size_t)(i * STRIDE) * ZF_PAGE_SIZE + 2048);
                }
            } else {
                /* Mode 2: Mark target page 12 as PROT_NONE during train & trigger */
                for (int i = 0; i < 16; i++) {
                    if (i != 4 * STRIDE) {
                        (void)*(volatile uint8_t *)(p + (size_t)i * ZF_PAGE_SIZE + 2048);
                    }
                    zf_clflush(p + (size_t)i * ZF_PAGE_SIZE);
                }
                if (mprotect(p + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE, ZF_PAGE_SIZE, PROT_NONE) != 0) {
                    perror("mprotect PROT_NONE");
                    exit(1);
                }
            }

            zf_barrier();
            zf_delay_cycles(4000);
            reset_set(ev_fns, ev_data);

            /* Train 3 steps (pages 0, 3, 6) + trigger step 4 (page 9) */
            for (volatile int i = 0; i < 4; i++) {
                load_fn(p + (size_t)(i * STRIDE) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            zf_barrier();
            zf_delay_cycles(mode == 1 ? 30000 : 14000);

            if (mode == 2) {
                /* Restore RW permission before probing page 12 (does not touch data) */
                if (mprotect(p + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE, ZF_PAGE_SIZE,
                             PROT_READ | PROT_WRITE) != 0) {
                    perror("mprotect RW");
                    exit(1);
                }
                zf_barrier();
            }

            /* For Cold_DTLB_RW (mode 1) and Prot_None_Target (mode 2), warm page 12's
             * DTLB at offset +2048 BEFORE timing offset 0 so probe latency reflects pure
             * cache residency (hit vs. DRAM miss) rather than a page-table walk! */
            if (mode == 1 || mode == 2) {
                (void)*(volatile uint8_t *)(p + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE + 2048);
                zf_barrier();
            }

            uint64_t dt = zf_time_load(p + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE);
            lats[t] = dt;
            if (dt < threshold) hits++;
        }

        qsort(lats, (size_t)trials, sizeof(uint64_t), zf_cmp_u64);
        printf("TLB_PERM,mode=%s,hits=%d/%d,median_cycles=%lu\n",
               names[mode], hits, trials, (unsigned long)lats[trials / 2]);
        fflush(stdout);
        free(lats);
    }
}

/*
 * Part B: Speculative / Transient Trigger Characterization
 * Uses a single static load instruction inside a conditional branch guarded by
 * a flushed condition (*cond_ptr).
 *   - Training steps (0, 3, 6) execute with *cond_ptr = 1 (architectural).
 *   - On step 4 (page 9), *cond_ptr = 0 is flushed from cache, creating a
 *     ~550-cycle branch-resolution window so the CPU speculatively executes
 *     the 4th strided load before squashing it.
 *   - The fenced variant inserts LFENCE after the branch, blocking transient
 *     execution of the 4th load and confirming 0% speculative trigger.
 */
__attribute__((noinline))
static uint64_t spec_step_nofence(const volatile int * const *cond_pp, const uint8_t *target) {
    uint64_t val = 0;
    if (**cond_pp) {
        asm volatile("movq (%1), %0\n" : "=r"(val) : "r"(target) : "memory");
    }
    return val;
}

__attribute__((noinline))
static uint64_t spec_step_fenced(const volatile int * const *cond_pp, const uint8_t *target) {
    uint64_t val = 0;
    if (**cond_pp) {
        zf_lfence();
        asm volatile("movq (%1), %0\n" : "=r"(val) : "r"(target) : "memory");
    }
    return val;
}

static void run_speculative_trigger(uint8_t *buf, uint64_t threshold, int trials) {
    uint8_t *cond_page = (uint8_t *)mmap(NULL, 2 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *allset_code = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *allset_data = (uint8_t *)mmap(NULL, 32 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (cond_page == MAP_FAILED || allset_code == MAP_FAILED || allset_data == MAP_FAILED) {
        perror("mmap spec");
        return;
    }
    memset(allset_code, 0x90, ZF_PAGE_SIZE);
    memset(allset_data, 0x22, 32 * ZF_PAGE_SIZE);
    zf_load_fn_t allset_fns[96];
    for (int s = 0; s < 32; s++) {
        for (int w = 0; w < 3; w++) {
            allset_fns[s * 3 + w] = zf_place_gadget(allset_code, (size_t)s * 128 + (size_t)w * 32 + (size_t)s);
        }
    }

    /* Two-hop pointer indirection on separate cache lines/pages widens the
     * branch-resolution window (~2x DRAM latency) across Zen 3, Zen 4, and Zen 5. */
    volatile int *cond_true  = (volatile int *)(cond_page + 64);
    volatile int *cond_false = (volatile int *)(cond_page + 512);
    *cond_true  = 1;
    *cond_false = 0;
    const volatile int **cond_true_pp  = (const volatile int **)(cond_page + ZF_PAGE_SIZE + 64);
    const volatile int **cond_false_pp = (const volatile int **)(cond_page + ZF_PAGE_SIZE + 512);
    *cond_true_pp  = cond_true;
    *cond_false_pp = cond_false;

    /* Separate L1-hot page for branch-predictor training (L1 hits do not disturb prefetcher) */
    uint8_t *l1_hot = buf + 35 * ZF_PAGE_SIZE;
    *l1_hot = 0x77;

    const char *names[4] = {"Arch_Taken", "Spec_Mispred", "Spec_ProtNone_Bypass", "Spec_Fenced"};
    static const size_t cl_offs[3] = {0, 1024, 2560};

    for (int mode = 0; mode < 4; mode++) {
        int hits = 0;
        uint64_t *lats = (uint64_t *)malloc((size_t)trials * sizeof(uint64_t));
        if (!lats) { perror("malloc"); exit(1); }

        uint32_t rng = 0x9e3779b9U ^ (uint32_t)(mode * 1013);
        for (int t = 0; t < trials; t++) {
            uint8_t *p = buf + (size_t)(t & 1) * 16 * ZF_PAGE_SIZE;
            uint8_t *trig_page = p + (size_t)(3 * STRIDE) * ZF_PAGE_SIZE;

            for (int i = 0; i < 16; i++) {
                (void)*(volatile uint8_t *)(p + (size_t)i * ZF_PAGE_SIZE + 2048);
                zf_clflush(p + (size_t)i * ZF_PAGE_SIZE);
            }
            if (mode == 2) {
                /* TLB Check Bypass: mark the transiently accessed triggering page
                 * (page 9) PROT_NONE while destination page 12 stays RW. Placed before
                 * prefetcher reset so the mprotect syscall does not perturb branch training. */
                if (mprotect(trig_page, ZF_PAGE_SIZE, PROT_NONE) != 0) {
                    perror("mprotect PROT_NONE trig");
                    exit(1);
                }
            }
            /* Cleanly evict all 32 sets x 3 ways so prior trials cannot carry over */
            for (int pg = 0; pg < 32; pg++) {
                for (int cl = 0; cl < 3; cl++) {
                    zf_clflush(allset_data + (size_t)pg * ZF_PAGE_SIZE + cl_offs[cl]);
                }
            }
            zf_barrier();
            zf_delay_cycles(4000);
            for (int idx = 0; idx < 96; idx++) {
                allset_fns[idx](allset_data + (size_t)(idx % 32) * ZF_PAGE_SIZE + cl_offs[idx / 32]);
                zf_mfence();
            }
            zf_barrier();
            zf_delay_cycles(1500);

            /* Pseudo-random training length in [16..55] prevents AMD's TAGE/loop
             * predictor from memorizing a periodic misprediction index. */
            rng = rng * 1664525U + 1013904223U;
            int n_pad = 16 + (int)((rng >> 16) % 40U);
            int total = n_pad + 4; /* n_pad L1-hot + 3 strided misses + 1 final step */

            (void)*(volatile uint8_t *)l1_hot;
            zf_clflush((const void *)cond_false);
            zf_clflush((const void *)cond_false_pp);
            zf_barrier();
            zf_delay_cycles(3000);

            const volatile int * const *conds[64];
            const uint8_t *targets[64];
            for (int k = 0; k < n_pad; k++) {
                conds[k] = cond_true_pp;
                targets[k] = l1_hot;
            }
            for (int i = 0; i < 3; i++) {
                conds[n_pad + i] = cond_true_pp;
                targets[n_pad + i] = p + (size_t)(i * STRIDE) * ZF_PAGE_SIZE;
            }
            conds[n_pad + 3] = (mode == 0) ? cond_true_pp : cond_false_pp;
            targets[n_pad + 3] = trig_page;
            zf_barrier();

            if (mode == 3) {
                for (int k = 0; k < total; k++) {
                    (void)spec_step_fenced(conds[k], targets[k]);
                    zf_mfence();
                }
            } else {
                for (int k = 0; k < total; k++) {
                    (void)spec_step_nofence(conds[k], targets[k]);
                    zf_mfence();
                }
            }

            zf_barrier();
            zf_delay_cycles(mode == 2 ? 16000 : 8000);

            uint64_t dt = zf_time_load(p + (size_t)(4 * STRIDE) * ZF_PAGE_SIZE);
            lats[t] = dt;
            if (dt < threshold) hits++;

            if (mode == 2) {
                if (mprotect(trig_page, ZF_PAGE_SIZE, PROT_READ | PROT_WRITE) != 0) {
                    perror("mprotect RW trig");
                    exit(1);
                }
            }
        }

        qsort(lats, (size_t)trials, sizeof(uint64_t), zf_cmp_u64);
        printf("SPEC_TRIG,mode=%s,hits=%d/%d,median_cycles=%lu\n",
               names[mode], hits, trials, (unsigned long)lats[trials / 2]);
        fflush(stdout);
        free(lats);
    }

    munmap(allset_data, 32 * ZF_PAGE_SIZE);
    munmap(allset_code, ZF_PAGE_SIZE);
    munmap(cond_page, 2 * ZF_PAGE_SIZE);
}

int main(int argc, char **argv) {
    int core = 8;
    int trials = 25;
    int opt;

    while ((opt = getopt(argc, argv, "c:t:h")) != -1) {
        switch (opt) {
        case 'c': core = atoi(optarg); break;
        case 't': trials = atoi(optarg); break;
        default:
            fprintf(stderr, "Usage: %s -c <core> [-t trials]\n", argv[0]);
            return 0;
        }
    }

    if (zf_pin_core(core) != 0) return 1;

    uint8_t *buf = (uint8_t *)mmap(NULL, 40 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *ev_data = (uint8_t *)mmap(NULL, 16 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *thrash_buf = (uint8_t *)mmap(NULL, TLB_THRASH_PAGES * ZF_PAGE_SIZE,
                                          PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *code = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE,
                                    PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (buf == MAP_FAILED || ev_data == MAP_FAILED ||
        thrash_buf == MAP_FAILED || code == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
#ifdef MADV_NOHUGEPAGE
    (void)madvise(thrash_buf, TLB_THRASH_PAGES * ZF_PAGE_SIZE, MADV_NOHUGEPAGE);
#endif
    memset(buf, 0x42, 40 * ZF_PAGE_SIZE);
    memset(ev_data, 0x5a, 16 * ZF_PAGE_SIZE);
    memset(thrash_buf, 0x11, TLB_THRASH_PAGES * ZF_PAGE_SIZE);
    memset(code, 0x90, ZF_PAGE_SIZE);

    zf_cal_t cal = zf_calibrate_threshold(buf);
    printf("CALIBRATION,core=%d,l1_hit=%lu,dram_miss=%lu,threshold=%lu\n",
           core, (unsigned long)cal.l1_hit_med,
           (unsigned long)cal.dram_miss_med, (unsigned long)cal.threshold);

    zf_load_fn_t load_fn = zf_place_gadget(code, 0x100);
    zf_load_fn_t ev_fns[4];
    for (int k = 0; k < 4; k++) {
        ev_fns[k] = zf_place_gadget(code, 0x400 + (size_t)k * 0x40);
    }

    run_tlb_and_perm(load_fn, ev_fns, buf, ev_data, thrash_buf, cal.threshold, trials);
    run_speculative_trigger(buf, cal.threshold, trials);

    munmap(code, ZF_PAGE_SIZE);
    munmap(thrash_buf, TLB_THRASH_PAGES * ZF_PAGE_SIZE);
    munmap(ev_data, 16 * ZF_PAGE_SIZE);
    munmap(buf, 40 * ZF_PAGE_SIZE);
    return 0;
}
