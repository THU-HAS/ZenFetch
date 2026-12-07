/*
 * Experiment 1: Cross-Page Stride Prefetcher Detection & Multi-Line Characterization
 *
 * Modes:
 *   curve : Measure probe latency across pages [0, max_pages) for a given (T, S).
 *   sweep : Measure prefetched cache-line count across T in [1..Tmax], S in [1..Smax].
 */

#include "../include/zenfetch.h"
#include <getopt.h>

#define PROBE_BUF_PAGES 4096 /* 16 MiB fresh buffer per probe */

/*
 * Three-stage stride prefetcher microbenchmark:
 *   1. Allocate a fresh 16 MiB anonymous shared region (MAP_LOCKED if permitted,
 *      else MAP_POPULATE) and initialize it with memset() to clear residual cache
 *      and prefetcher state across probes.
 *   2. Flush target pages [0..probe_page] via clflush.
 *   3. Train the cross-page stride prefetcher with `train_step` L1D misses at
 *      stride `stride * 4 KB`, timing each training load into a scratch array.
 *   4. Time a probe load at `probe_page * 4 KB` using RDPRU.
 */
static uint64_t probe_once(int train_step, int stride, int probe_page) {
    size_t np = PROBE_BUF_PAGES;
    size_t min_p = (size_t)probe_page + 16;
    if ((size_t)(train_step + 2) * (size_t)stride + 16 > min_p) {
        min_p = (size_t)(train_step + 2) * (size_t)stride + 16;
    }
    if (min_p > np) np = min_p;

    uint8_t *buf = (uint8_t *)mmap(NULL, np * ZF_PAGE_SIZE,
                                   PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_ANONYMOUS | MAP_LOCKED, -1, 0);
    if (buf == MAP_FAILED) {
        buf = (uint8_t *)mmap(NULL, np * ZF_PAGE_SIZE,
                              PROT_READ | PROT_WRITE,
                              MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
        if (buf == MAP_FAILED) {
            perror("mmap");
            exit(1);
        }
    }
    memset(buf, 1, np * ZF_PAGE_SIZE);

    volatile uint64_t *res = (volatile uint64_t *)calloc(1024, sizeof(uint64_t));
    if (!res) {
        perror("calloc");
        exit(1);
    }

    int flush_end = probe_page + 1;
    if (train_step * stride > flush_end) flush_end = train_step * stride;
    for (int i = 0; i < flush_end; i++) {
        zf_clflush(buf + (size_t)i * ZF_PAGE_SIZE);
    }
    zf_barrier();
    zf_delay_cycles(10000);

    /* Stage 2: Stride training (train_step L1D misses at stride * 4 KB) */
    for (volatile int i = 0; i < train_step; i++) {
        uint64_t s0 = zf_rdpru();
        void *p = buf + (size_t)(i * stride) * ZF_PAGE_SIZE;
        __asm__ volatile(
            "xor %%rax, %%rax\n\t"
            "movq (%0), %%rax\n\t"
            "mfence\n\t"
            :: "c"(p) : "rax", "memory");
        res[i & 1023] = zf_rdpru() - s0;
    }
    zf_barrier();
    zf_delay_cycles(10000);

    /* Stage 3: Timed probe */
    uint64_t dt = zf_time_load(buf + (size_t)probe_page * ZF_PAGE_SIZE);

    free((void *)res);
    munmap(buf, np * ZF_PAGE_SIZE);
    zf_delay_cycles(1000);
    return dt;
}

static uint64_t probe_median(int train_step, int stride, int probe_page, int reps) {
    uint64_t samples[64];
    if (reps > 64) reps = 64;
    if (reps < 1) reps = 1;
    for (int r = 0; r < reps; r++) {
        samples[r] = probe_once(train_step, stride, probe_page);
    }
    qsort(samples, (size_t)reps, sizeof(uint64_t), zf_cmp_u64);
    return samples[reps / 2];
}

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  -c <core>        Logical CPU core to pin (default: 0)\n"
            "  -m <curve|sweep> Mode (default: curve)\n"
            "  -t <train_step>  Training accesses for curve / max T for sweep (default: 8)\n"
            "  -s <stride>      Page stride for curve / max S for sweep (default: 1)\n"
            "  -p <pages>       Number of pages to probe in curve mode (default: 25)\n"
            "  -r <reps>        Repetitions per probe point for median (default: 5)\n",
            prog);
}

int main(int argc, char **argv) {
    int core = 0;
    const char *mode = "curve";
    int train_step = 8;
    int stride = 1;
    int pages = 25;
    int reps = 5;
    int opt;

    while ((opt = getopt(argc, argv, "c:m:t:s:p:r:h")) != -1) {
        switch (opt) {
        case 'c': core = atoi(optarg); break;
        case 'm': mode = optarg; break;
        case 't': train_step = atoi(optarg); break;
        case 's': stride = atoi(optarg); break;
        case 'p': pages = atoi(optarg); break;
        case 'r': reps = atoi(optarg); break;
        default: usage(argv[0]); return 0;
        }
    }

    if (zf_pin_core(core) != 0) return 1;

    uint8_t *cal_buf = (uint8_t *)mmap(NULL, 4 * ZF_PAGE_SIZE,
                                       PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (cal_buf == MAP_FAILED) {
        perror("mmap cal");
        return 1;
    }
    memset(cal_buf, 0x11, 4 * ZF_PAGE_SIZE);
    zf_cal_t cal = zf_calibrate_threshold(cal_buf);
    munmap(cal_buf, 4 * ZF_PAGE_SIZE);

    fprintf(stderr, "# core=%d l1_hit_med=%lu dram_miss_med=%lu threshold=%lu\n",
            core, (unsigned long)cal.l1_hit_med,
            (unsigned long)cal.dram_miss_med, (unsigned long)cal.threshold);

    if (strcmp(mode, "curve") == 0) {
        printf("page,is_train,median_cycles,prefetched\n");
        int prefetched_cnt = 0;
        for (int p = 0; p < pages; p++) {
            uint64_t lat = probe_median(train_step, stride, p, reps);
            int is_train = (p < train_step * stride && (p % stride == 0)) ? 1 : 0;
            int is_pref = (!is_train && p > (train_step - 1) * stride && lat < cal.threshold) ? 1 : 0;
            if (is_pref) prefetched_cnt++;
            printf("%d,%d,%lu,%d\n", p, is_train, (unsigned long)lat, is_pref);
        }
        fprintf(stderr, "# train_step=%d stride=%d prefetched_lines=%d\n",
                train_step, stride, prefetched_cnt);
    } else if (strcmp(mode, "sweep") == 0) {
        int tmax = train_step;
        int smax = stride;
        printf("train_step,stride,prefetched_count,max_ahead_steps\n");
        for (int t = 1; t <= tmax; t++) {
            for (int s = 1; s <= smax; s++) {
                int count = 0;
                int max_k = 0;
                int last_train_page = (t - 1) * s;
                /* Probe up to 16 stride steps ahead of the last training access */
                for (int k = 1; k <= 16; k++) {
                    int probe_p = last_train_page + k * s;
                    uint64_t lat = probe_median(t, s, probe_p, reps);
                    if (lat < cal.threshold) {
                        count++;
                        max_k = k;
                    } else if (k >= 4 && count == 0) {
                        break;
                    }
                }
                printf("%d,%d,%d,%d\n", t, s, count, max_k);
                fflush(stdout);
            }
        }
    } else {
        fprintf(stderr, "Unknown mode: %s\n", mode);
        return 1;
    }

    return 0;
}
