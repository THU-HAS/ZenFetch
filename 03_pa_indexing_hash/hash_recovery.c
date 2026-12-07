/*
 * Experiment 3B: Collision-Oracle-Guided 12-Bit IPA Hash Recovery & Validation
 *
 * Modes:
 *   step1    : Sweep all 4,092 byte offsets on a separate 4 KB page against a fixed
 *              training load -> recovers the unique colliding offset per 4 KB page.
 *   step2    : 2 MiB huge-page differential bit-flip test over PA[12:20] -> proves
 *              each flipped bit b in PA[12:20] shifts the unique colliding offset in
 *              PA[0:11] by exact XOR (1 << (b - 12)).
 *   validate : Validate H(IPA) = PA[11:0] ^ PA[23:12] ^ PA[35:24] ^ PA[47:36]
 *              across N (default 1,000) random distinct physical pages.
 */

#include "../include/zenfetch.h"
#include <getopt.h>

#ifndef MAP_HUGE_2MB
#define MAP_HUGE_2MB (21 << 26)
#endif

/*
 * Same-page idempotent evictor: places 4 load-ret gadgets on the SAME physical
 * page as `train_page` with matching low 5 offset bits (e.g., 0x200, 0x240, 0x280,
 * 0x2c0 for train_off=0x100), guaranteeing identical upper-PA hash and set index
 * to cleanly evict the 3-way LRU entry before every single oracle trial.
 */
static void place_same_page_evictors(uint8_t *train_page, size_t train_off,
                                     zf_load_fn_t ev_fns[4]) {
    size_t low5 = train_off & 0x1fU;
    for (int k = 0; k < 4; k++) {
        ev_fns[k] = zf_place_gadget(train_page, 0x200 + (size_t)k * 0x40 + low5);
    }
}

static int collision_oracle(zf_load_fn_t train_fn, zf_load_fn_t trigger_fn,
                            zf_load_fn_t ev_fns[4], uint8_t *ev_data,
                            uint8_t *buf, size_t buf_slices, size_t *slice_cursor,
                            uint64_t threshold, int reps) {
    (void)buf_slices;
    const int stride = 3;
    int hits = 0;

    for (int r = 0; r < reps; r++) {
        /* Alternate between 2 slices (32 pages total < 96-entry L1 DTLB) and warm
         * L1 DTLB at offset +2048 so probe latency reflects pure cache residency. */
        size_t sidx = ((*slice_cursor)++) & 1U;
        uint8_t *p = buf + sidx * 16 * ZF_PAGE_SIZE;

        for (int i = 0; i < 16; i++) {
            (void)*(volatile uint8_t *)(p + (size_t)i * ZF_PAGE_SIZE + 2048);
            zf_clflush(p + (size_t)i * ZF_PAGE_SIZE);
        }
        for (int k = 0; k < 4; k++) zf_clflush(ev_data + (size_t)k * 2 * ZF_PAGE_SIZE);
        zf_barrier();
        zf_delay_cycles(4000);
        for (int k = 0; k < 4; k++) {
            ev_fns[k](ev_data + (size_t)k * 2 * ZF_PAGE_SIZE);
            zf_mfence();
        }
        zf_barrier();
        zf_delay_cycles(1500);

        /* Train 3 steps with train_fn (below threshold TR=4) */
        for (volatile int i = 0; i < 3; i++) {
            train_fn(p + (size_t)(i * stride) * ZF_PAGE_SIZE);
            zf_mfence();
        }
        /* Invoke trigger_fn via retpoline so IBP cannot transiently execute a stale gadget */
        zf_call_gadget_nospec(trigger_fn, p + (size_t)(3 * stride) * ZF_PAGE_SIZE);
        zf_barrier();
        zf_delay_cycles(8000);

        uint64_t dt = zf_time_load(p + (size_t)(4 * stride) * ZF_PAGE_SIZE);
        if (dt < threshold) hits++;
    }
    return hits;
}

/*
 * Fill a 4 KB page with non-overlapping 4-byte load-ret gadgets at all offsets
 * `phase + 4*k` (phase in 0..3). Doing 4 phases avoids self-modifying code (SMC)
 * stalls between consecutive byte offsets during a full 4,092-offset page sweep.
 */
static void fill_page_phase(uint8_t *page, int phase) {
    memset(page, 0x90, ZF_PAGE_SIZE);
    for (size_t off = (size_t)phase; off <= ZF_PAGE_SIZE - 4; off += 4) {
        memcpy(page + off, ZF_LOAD_RET_GADGET, 4);
    }
    __builtin___clear_cache((char *)page, (char *)(page + ZF_PAGE_SIZE));
    zf_cpuid_serialize();
}

static int sweep_4kb_page(zf_load_fn_t train_fn, uint8_t *cand_page,
                          zf_load_fn_t ev_fns[4], uint8_t *ev_data,
                          uint8_t *buf, size_t buf_slices, size_t *cursor,
                          uint64_t threshold, int *out_found_off,
                          int *out_confirm_hits, FILE *csv_fp) {
    int scores[ZF_PAGE_SIZE];
    int reps_rec[ZF_PAGE_SIZE];
    memset(scores, 0, sizeof(scores));
    memset(reps_rec, 0, sizeof(reps_rec));

    int found = 0;
    int found_off = -1;
    int found_hc = 0;
    const int fast_reps = 5;
    const int confirm_reps = 10;

    for (int phase = 0; phase < 4; phase++) {
        fill_page_phase(cand_page, phase);
        for (size_t off = (size_t)phase; off <= ZF_PAGE_SIZE - 4; off += 4) {
            zf_load_fn_t cand = (zf_load_fn_t)(cand_page + off);
            int h = collision_oracle(train_fn, cand, ev_fns, ev_data, buf, buf_slices, cursor, threshold, fast_reps);
            scores[off] = h;
            reps_rec[off] = fast_reps;
            if (h >= 2) {
                int hc = collision_oracle(train_fn, cand, ev_fns, ev_data, buf, buf_slices, cursor, threshold, confirm_reps);
                scores[off] = hc;
                reps_rec[off] = confirm_reps;
                if (hc >= 6) {
                    found++;
                    found_off = (int)off;
                    found_hc = hc;
                }
            }
        }
    }

    if (csv_fp) {
        for (size_t off = 0; off <= ZF_PAGE_SIZE - 4; off++) {
            fprintf(csv_fp, "%zu,%d,%d\n", off, scores[off], reps_rec[off]);
        }
    }

    if (out_found_off) *out_found_off = found_off;
    if (out_confirm_hits) *out_confirm_hits = found_hc;
    return found;
}

static int run_step1(uint8_t *ev_data, uint8_t *buf, size_t buf_slices, uint64_t threshold,
                     const char *csv_path) {
    uint8_t *code1 = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
                                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *code2 = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
                                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (code1 == MAP_FAILED || code2 == MAP_FAILED) {
        perror("mmap code");
        if (code1 != MAP_FAILED) munmap(code1, ZF_PAGE_SIZE);
        if (code2 != MAP_FAILED) munmap(code2, ZF_PAGE_SIZE);
        return 1;
    }
    memset(code1, 0x90, ZF_PAGE_SIZE);
    memset(code2, 0x90, ZF_PAGE_SIZE);

    size_t train_off = 0x100;
    uint64_t pa1 = zf_virt_to_phys(code1 + train_off);
    uint64_t pa2_base = zf_virt_to_phys(code2);
    if (pa1 && pa2_base && zf_collision_offset(pa1, pa2_base) > ZF_PAGE_SIZE - 4) {
        train_off = 0x120;
        pa1 = zf_virt_to_phys(code1 + train_off);
    }

    zf_load_fn_t ev_fns[4];
    size_t cursor = 0;
    int inplace = 0;
    int found = 0, found_off = -1, confirm_hits = 0;

    /* Retry once at train_off=0x120 if unprivileged sweep hits the 3/4096 page-end edge (0xffd..0xfff). */
    for (int attempt = 0; attempt < 2; attempt++) {
        if (attempt > 0) {
            train_off = (train_off == 0x100) ? 0x120 : 0x140;
            pa1 = zf_virt_to_phys(code1 + train_off);
            memset(code1, 0x90, ZF_PAGE_SIZE);
        }
        zf_load_fn_t train_fn = zf_place_gadget(code1, train_off);
        place_same_page_evictors(code1, train_off, ev_fns);

        (void)collision_oracle(train_fn, train_fn, ev_fns, ev_data, buf, buf_slices, &cursor, threshold, 2);
        inplace = collision_oracle(train_fn, train_fn, ev_fns, ev_data, buf, buf_slices, &cursor, threshold, 10);

        FILE *fp = csv_path ? fopen(csv_path, "w") : NULL;
        if (fp) fprintf(fp, "offset,hits,reps\n");

        found_off = -1;
        confirm_hits = 0;
        found = sweep_4kb_page(train_fn, code2, ev_fns, ev_data, buf, buf_slices, &cursor, threshold,
                               &found_off, &confirm_hits, fp);
        if (fp) fclose(fp);
        if (found == 1) break;
    }

    if (found >= 1 && found_off >= 0) {
        uint64_t pa2 = pa2_base ? (pa2_base + (size_t)found_off) : 0;
        int hash_match = (pa1 && pa2) ? (zf_pa_hash(pa1) == zf_pa_hash(pa2)) : -1;
        printf("STEP1_HIT,offset=0x%03x,confirm_hits=%d,confirm_reps=10,"
               "pa1=0x%lx,pa2=0x%lx,h1=0x%03x,h2=0x%03x,hash_match=%d\n",
               (unsigned)found_off, confirm_hits,
               (unsigned long)pa1, (unsigned long)pa2,
               pa1 ? zf_pa_hash(pa1) : 0,
               pa2 ? zf_pa_hash(pa2) : 0,
               hash_match);
    }

    int pred_off = (pa1 && pa2_base) ? (int)zf_collision_offset(pa1, pa2_base) : -1;
    int exact_match = (pred_off < 0) ? -1 : ((found == 1 && found_off == pred_off) ? 1 : 0);
    char found_str[16], pred_str[16];
    if (found_off >= 0) snprintf(found_str, sizeof(found_str), "0x%03x", (unsigned)found_off);
    else snprintf(found_str, sizeof(found_str), "none");
    if (pred_off >= 0) snprintf(pred_str, sizeof(pred_str), "0x%03x", (unsigned)pred_off);
    else snprintf(pred_str, sizeof(pred_str), "none");
    printf("STEP1_SUMMARY,inplace_hits=%d,inplace_reps=10,collisions_found=%d,"
           "found_offset=%s,predicted_offset=%s,exact_match=%d\n",
           inplace, found, found_str, pred_str, exact_match);

    munmap(code1, ZF_PAGE_SIZE);
    munmap(code2, ZF_PAGE_SIZE);
    return (found == 1) ? 0 : 1;
}

static int run_step2_hugepage(uint8_t *ev_data, uint8_t *buf, size_t buf_slices, uint64_t threshold) {
    uint8_t *hp = (uint8_t *)mmap(NULL, ZF_HUGE_2MB,
                                  PROT_READ | PROT_WRITE | PROT_EXEC,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE |
                                  MAP_HUGETLB | MAP_HUGE_2MB, -1, 0);
    if (hp == MAP_FAILED) {
        fprintf(stderr, "STEP2_ERROR: mmap(MAP_HUGETLB | MAP_HUGE_2MB) failed (%s). "
                        "Allocate >= 2 hugepages via: echo 4 | sudo tee /proc/sys/vm/nr_hugepages\n",
                strerror(errno));
        printf("STEP2_SUMMARY,status=no_hugepages,bits_tested=0,bits_matched=0\n");
        return 2;
    }
    memset(hp, 0x90, ZF_HUGE_2MB);

    const size_t base_off = 0x100;
    zf_load_fn_t train_fn = zf_place_gadget(hp, base_off);
    zf_load_fn_t ev_fns[4];
    place_same_page_evictors(hp, base_off, ev_fns);
    uint64_t pa_base = zf_virt_to_phys(hp + base_off);

    size_t cursor = 0;
    (void)collision_oracle(train_fn, train_fn, ev_fns, ev_data, buf, buf_slices, &cursor, threshold, 2);

    int bits_tested = 0;
    int bits_matched = 0;

    for (int b = 12; b <= 20; b++) {
        uint8_t *cand_page = hp + (1ULL << b);
        int found_off = -1, confirm_hits = 0;
        int found = 0;
        for (int attempt = 0; attempt < 3; attempt++) {
            found = sweep_4kb_page(train_fn, cand_page, ev_fns, ev_data, buf, buf_slices, &cursor, threshold,
                                   &found_off, &confirm_hits, NULL);
            if (found == 1) break;
        }

        size_t expected_off = base_off ^ (1ULL << (b - 12));
        size_t observed_xor = (found_off >= 0) ? (base_off ^ (size_t)found_off) : 0;
        int ok = (found == 1 && (size_t)found_off == expected_off);
        bits_tested++;
        if (ok) bits_matched++;

        char found_str[16];
        if (found_off >= 0) snprintf(found_str, sizeof(found_str), "0x%03x", (unsigned)found_off);
        else snprintf(found_str, sizeof(found_str), "none");
        printf("STEP2_BIT,pa_bit=%d,expected_off=0x%03zx,found_off=%s,"
               "observed_xor=0x%03zx,collisions=%d,matched=%d,base_pa=0x%lx\n",
               b, expected_off, found_str,
               observed_xor, found, ok, (unsigned long)pa_base);
        fflush(stdout);
    }

    printf("STEP2_SUMMARY,status=ok,bits_tested=%d,bits_matched=%d\n",
           bits_tested, bits_matched);
    munmap(hp, ZF_HUGE_2MB);
    return (bits_matched == bits_tested) ? 0 : 1;
}

static int run_validate(uint8_t *ev_data, uint8_t *buf, size_t buf_slices, uint64_t threshold, int n_pairs) {
    size_t pool_pages = (size_t)n_pairs + 16;
    uint8_t *pool = (uint8_t *)mmap(NULL, pool_pages * ZF_PAGE_SIZE,
                                    PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (pool == MAP_FAILED) { perror("mmap pool"); return 1; }
    memset(pool, 0x90, pool_pages * ZF_PAGE_SIZE);

    uint64_t test_pa = zf_virt_to_phys(pool);
    if (test_pa == 0) {
        fprintf(stderr, "VALIDATE_ERROR: /proc/self/pagemap returned PFN=0 (run with sudo).\n");
        printf("VALIDATE_SUMMARY,status=no_pagemap,pairs=0,match_hits=0,control_hits=0\n");
        munmap(pool, pool_pages * ZF_PAGE_SIZE);
        return 2;
    }

    /* Fixed training load on page 0 + same-page idempotent evictors */
    uint8_t *train_page = pool;
    zf_load_fn_t f_train = zf_place_gadget(train_page, 0x100);
    zf_load_fn_t ev_fns[4];
    place_same_page_evictors(train_page, 0x100, ev_fns);
    uint64_t pa1 = zf_virt_to_phys(train_page + 0x100);

    size_t cursor = 0;
    (void)collision_oracle(f_train, f_train, ev_fns, ev_data, buf, buf_slices, &cursor, threshold, 2);

    int tested = 0;
    int match_pass = 0;
    int ctrl_pass = 0;

    for (int i = 1; i < (int)pool_pages && tested < n_pairs; i++) {
        uint8_t *cand_page = pool + (size_t)i * ZF_PAGE_SIZE;
        uint64_t pa_cand_base = zf_virt_to_phys(cand_page);
        if (!pa_cand_base || (pa1 & ~0xfffULL) == (pa_cand_base & ~0xfffULL)) continue;

        uint16_t pred_off = zf_collision_offset(pa1, pa_cand_base);
        if (pred_off > ZF_PAGE_SIZE - 4) continue;
        uint16_t ctrl_off = (uint16_t)((pred_off ^ 0x100U) & 0xfffU);
        if (ctrl_off > ZF_PAGE_SIZE - 4) ctrl_off = (uint16_t)(pred_off ^ 0x080U);

        /* Place, test, and clear f_match BEFORE f_ctrl so indirect branch
         * speculation cannot transiently execute f_match during the control test. */
        zf_load_fn_t f_match = zf_place_gadget(cand_page, pred_off);
        int hm = collision_oracle(f_train, f_match, ev_fns, ev_data, buf, buf_slices, &cursor, threshold, 5);
        zf_clear_gadget(cand_page, pred_off);

        zf_load_fn_t f_ctrl = zf_place_gadget(cand_page, ctrl_off);
        int hc = collision_oracle(f_train, f_ctrl, ev_fns, ev_data, buf, buf_slices, &cursor, threshold, 5);
        zf_clear_gadget(cand_page, ctrl_off);

        if (hm >= 3) match_pass++;
        if (hc >= 3) ctrl_pass++;
        tested++;
    }

    printf("VALIDATE_SUMMARY,status=ok,pairs=%d,match_hits=%d,control_hits=%d\n",
           tested, match_pass, ctrl_pass);
    munmap(pool, pool_pages * ZF_PAGE_SIZE);
    return (tested > 0 && match_pass >= (tested * 95) / 100 && ctrl_pass <= (tested * 2) / 100) ? 0 : 1;
}

int main(int argc, char **argv) {
    int core = 0;
    const char *mode = "step1";
    const char *csv_path = NULL;
    int n_pairs = 1000;
    int opt;

    while ((opt = getopt(argc, argv, "c:m:n:f:h")) != -1) {
        switch (opt) {
        case 'c': core = atoi(optarg); break;
        case 'm': mode = optarg; break;
        case 'n': n_pairs = atoi(optarg); break;
        case 'f': csv_path = optarg; break;
        default:
            fprintf(stderr, "Usage: %s -c <core> -m <step1|step2|validate> [-n pairs] [-f sweep.csv]\n", argv[0]);
            return 0;
        }
    }

    if (zf_pin_core(core) != 0) return 1;

    const size_t buf_slices = 2;
    uint8_t *buf = (uint8_t *)mmap(NULL, buf_slices * 16 * ZF_PAGE_SIZE,
                                   PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (buf == MAP_FAILED) { perror("mmap buf"); return 1; }
    memset(buf, 0x42, buf_slices * 16 * ZF_PAGE_SIZE);

    uint8_t *ev_data = (uint8_t *)mmap(NULL, 16 * ZF_PAGE_SIZE,
                                       PROT_READ | PROT_WRITE,
                                       MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (ev_data == MAP_FAILED) { perror("mmap ev_data"); return 1; }
    memset(ev_data, 0x5a, 16 * ZF_PAGE_SIZE);

    zf_cal_t cal = zf_calibrate_threshold(buf);
    printf("CALIBRATION,core=%d,l1_hit=%lu,dram_miss=%lu,threshold=%lu\n",
           core, (unsigned long)cal.l1_hit_med,
           (unsigned long)cal.dram_miss_med, (unsigned long)cal.threshold);

    int rc = 0;
    if (strcmp(mode, "step1") == 0) {
        rc = run_step1(ev_data, buf, buf_slices, cal.threshold, csv_path);
    } else if (strcmp(mode, "step2") == 0) {
        rc = run_step2_hugepage(ev_data, buf, buf_slices, cal.threshold);
    } else if (strcmp(mode, "validate") == 0) {
        rc = run_validate(ev_data, buf, buf_slices, cal.threshold, n_pairs);
    } else {
        fprintf(stderr, "Unknown mode: %s\n", mode);
        rc = 1;
    }

    munmap(ev_data, 16 * ZF_PAGE_SIZE);
    munmap(buf, buf_slices * 16 * ZF_PAGE_SIZE);
    return rc;
}
