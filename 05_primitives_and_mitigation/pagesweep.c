/*
 * Experiment 5A: PageSweep — Blind IPA Collision Localization
 *
 * Locates the unique colliding load instruction offset within a 4 KB executable
 * page against a target load at an unknown physical address, using ONLY timing
 * feedback from the collision oracle (no /proc/self/pagemap or root required).
 *
 * When executed with CAP_SYS_ADMIN (sudo), additionally verifies the recovered
 * offset against the analytical 12-bit XOR hash H(IPA).
 */

#include "../include/zenfetch.h"
#include <getopt.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void place_same_page_evictors(uint8_t *train_page, size_t train_off,
                                     zf_load_fn_t ev_fns[4]) {
    size_t low5 = train_off & 0x1fU;
    for (int k = 0; k < 4; k++) {
        ev_fns[k] = zf_place_gadget(train_page, 0x200 + (size_t)k * 0x40 + low5);
    }
}

static void fill_page_phase(uint8_t *page, int phase) {
    memset(page, 0x90, ZF_PAGE_SIZE);
    for (size_t off = (size_t)phase; off <= ZF_PAGE_SIZE - 4; off += 4) {
        memcpy(page + off, ZF_LOAD_RET_GADGET, 4);
    }
    __builtin___clear_cache((char *)page, (char *)(page + ZF_PAGE_SIZE));
    zf_cpuid_serialize();
}

static int collision_oracle(zf_load_fn_t train_fn, zf_load_fn_t trigger_fn,
                            zf_load_fn_t ev_fns[4], uint8_t *ev_data,
                            uint8_t *buf, size_t *cursor,
                            uint64_t threshold, int reps) {
    const int stride = 3;
    int hits = 0;

    for (int r = 0; r < reps; r++) {
        size_t sidx = ((*cursor)++) & 1U;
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

        for (volatile int i = 0; i < 3; i++) {
            train_fn(p + (size_t)(i * stride) * ZF_PAGE_SIZE);
            zf_mfence();
        }
        zf_call_gadget_nospec(trigger_fn, p + (size_t)(3 * stride) * ZF_PAGE_SIZE);
        zf_barrier();
        zf_delay_cycles(8000);

        if (zf_time_load(p + (size_t)(4 * stride) * ZF_PAGE_SIZE) < threshold) {
            hits++;
        }
    }
    return hits;
}

int main(int argc, char **argv) {
    int core = 8;
    int trials = 3;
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

    uint8_t *buf = (uint8_t *)mmap(NULL, 32 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *ev_data = (uint8_t *)mmap(NULL, 16 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                       MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (buf == MAP_FAILED || ev_data == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    memset(buf, 0x42, 32 * ZF_PAGE_SIZE);
    memset(ev_data, 0x5a, 16 * ZF_PAGE_SIZE);

    zf_cal_t cal = zf_calibrate_threshold(buf);
    printf("CALIBRATION,core=%d,l1_hit=%lu,dram_miss=%lu,threshold=%lu\n",
           core, (unsigned long)cal.l1_hit_med,
           (unsigned long)cal.dram_miss_med, (unsigned long)cal.threshold);

    int success = 0;
    double total_ms = 0.0;

    for (int tr = 0; tr < trials; tr++) {
        uint8_t *target_page = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE,
                                               PROT_READ | PROT_WRITE | PROT_EXEC,
                                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
        uint8_t *sweep_page = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE,
                                              PROT_READ | PROT_WRITE | PROT_EXEC,
                                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
        if (target_page == MAP_FAILED || sweep_page == MAP_FAILED) {
            perror("mmap page");
            if (target_page != MAP_FAILED) munmap(target_page, ZF_PAGE_SIZE);
            if (sweep_page != MAP_FAILED) munmap(sweep_page, ZF_PAGE_SIZE);
            return 1;
        }
        memset(target_page, 0x90, ZF_PAGE_SIZE);
        memset(sweep_page, 0x90, ZF_PAGE_SIZE);

        /* Keep target_off in [0x100, 0x1c0] so it never overlaps ev_fns at 0x200..0x2ff */
        size_t target_off = 0x100 + (size_t)(tr % 7) * 0x20;
        zf_load_fn_t target_fn = zf_place_gadget(target_page, target_off);
        zf_load_fn_t ev_fns[4];
        place_same_page_evictors(target_page, target_off, ev_fns);

        size_t cursor = 0;
        (void)collision_oracle(target_fn, target_fn, ev_fns, ev_data, buf, &cursor, cal.threshold, 2);

        double t0 = now_ms();
        int found_off = -1;
        int confirm_hits = 0;
        int tested = 0;

        /* Up to 2 blind passes (handles rare OS tick or 3/4096 page-end 0xffd..0xfff edge) */
        for (int pass = 0; pass < 2 && found_off < 0; pass++) {
            if (pass > 0) {
                memset(target_page, 0x90, ZF_PAGE_SIZE);
                target_off += 0x04;
                target_fn = zf_place_gadget(target_page, target_off);
                place_same_page_evictors(target_page, target_off, ev_fns);
            }
            for (int phase = 0; phase < 4 && found_off < 0; phase++) {
                fill_page_phase(sweep_page, phase);
                for (size_t off = (size_t)phase; off <= ZF_PAGE_SIZE - 4; off += 4) {
                    tested++;
                    zf_load_fn_t cand = (zf_load_fn_t)(sweep_page + off);
                    int h = collision_oracle(target_fn, cand, ev_fns, ev_data, buf, &cursor, cal.threshold, 3);
                    if (h >= 2) {
                        int hc = collision_oracle(target_fn, cand, ev_fns, ev_data, buf, &cursor, cal.threshold, 10);
                        if (hc >= 7) {
                            found_off = (int)off;
                            confirm_hits = hc;
                            break;
                        }
                    }
                }
            }
        }
        double elapsed_ms = now_ms() - t0;
        total_ms += elapsed_ms;

        /* Optional analytical verification when /proc/self/pagemap is accessible */
        uint64_t pa1 = zf_virt_to_phys(target_page + target_off);
        uint64_t pa2_base = zf_virt_to_phys(sweep_page);
        int hash_verified = -1;
        int pred_off = -1;
        if (pa1 && pa2_base) {
            pred_off = (int)zf_collision_offset(pa1, pa2_base);
            if (found_off >= 0) {
                hash_verified = (zf_pa_hash(pa1) == zf_pa_hash(pa2_base + (size_t)found_off)) ? 1 : 0;
            } else if (pred_off > (int)(ZF_PAGE_SIZE - 4)) {
                /* Rare 3/4096 edge case where colliding offset is in 0xffd..0xfff */
                hash_verified = -2;
            } else {
                hash_verified = 0;
            }
        }

        if (found_off >= 0 && (hash_verified == 1 || hash_verified == -1)) {
            success++;
        }

        char found_str[16], pred_str[16];
        if (found_off >= 0) snprintf(found_str, sizeof(found_str), "0x%03x", (unsigned)found_off);
        else snprintf(found_str, sizeof(found_str), "none");
        if (pred_off >= 0) snprintf(pred_str, sizeof(pred_str), "0x%03x", (unsigned)pred_off);
        else snprintf(pred_str, sizeof(pred_str), "none");
        printf("PAGESWEEP_TRIAL,trial=%d,found_off=%s,confirm_hits=%d/10,"
               "offsets_tested=%d,elapsed_ms=%.2f,pred_off=%s,hash_verified=%d\n",
               tr, found_str, confirm_hits, tested, elapsed_ms, pred_str, hash_verified);
        fflush(stdout);

        munmap(target_page, ZF_PAGE_SIZE);
        munmap(sweep_page, ZF_PAGE_SIZE);
    }

    printf("PAGESWEEP_SUMMARY,trials=%d,success=%d,avg_elapsed_ms=%.2f\n",
           trials, success, total_ms / (trials > 0 ? trials : 1));

    munmap(ev_data, 16 * ZF_PAGE_SIZE);
    munmap(buf, 32 * ZF_PAGE_SIZE);
    return (success == trials) ? 0 : 1;
}
