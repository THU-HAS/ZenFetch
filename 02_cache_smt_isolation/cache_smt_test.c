/*
 * Experiment 2: Controlled-State Cache Residency & SMT Isolation Characterization
 *
 * Subtests:
 *   1. Cache-residency latency histogram (L1 / L2 via L1-eviction / SMT1 / L3 / DRAM)
 *      and cross-page stride prefetcher trigger rate at each residency level.
 *   2. SMT prefetcher-state isolation: same-SMT vs. cross-SMT out-of-thread trigger.
 */

#include "../include/zenfetch.h"
#include <getopt.h>
#include <stdatomic.h>

typedef struct {
    int helper_core;
    uint8_t *buf;
    int train_step;
    int stride;
    atomic_int cmd;   /* 0=idle, 1=touch_train_pages, 2=trigger_step3, -1=exit */
    atomic_int done;
    zf_load_fn_t fn;
} helper_ctx_t;

static void *helper_worker(void *arg) {
    helper_ctx_t *ctx = (helper_ctx_t *)arg;
    zf_pin_thread(ctx->helper_core);
    while (1) {
        int c = atomic_load_explicit(&ctx->cmd, memory_order_acquire);
        if (c == 0) {
            asm volatile("pause");
            continue;
        }
        if (c == -1) break;
        if (c == 1) {
            /* Touch training pages in non-strided order so the helper itself
             * does not train the cross-page stride prefetcher. */
            static const int perm4[4] = {2, 0, 3, 1};
            for (int i = 0; i < ctx->train_step; i++) {
                int idx = (ctx->train_step == 4) ? perm4[i] : i;
                volatile uint8_t v = ctx->buf[(size_t)(idx * ctx->stride) * ZF_PAGE_SIZE];
                (void)v;
                zf_mfence();
            }
            zf_barrier();
        } else if (c == 2) {
            ctx->fn(ctx->buf + (size_t)(3 * ctx->stride) * ZF_PAGE_SIZE);
            zf_barrier();
        }
        atomic_store_explicit(&ctx->cmd, 0, memory_order_release);
        atomic_store_explicit(&ctx->done, 1, memory_order_release);
    }
    return NULL;
}

static void invoke_helper(helper_ctx_t *ctx, int cmd) {
    atomic_store_explicit(&ctx->done, 0, memory_order_release);
    atomic_store_explicit(&ctx->cmd, cmd, memory_order_release);
    while (!atomic_load_explicit(&ctx->done, memory_order_acquire)) {
        asm volatile("pause");
    }
}

/* Evict L1D set 0 (up to 12-way / 48 KB L1D on Zen 5) while keeping lines resident in L2 */
static void evict_l1_set0_to_l2(uint8_t *ev_buf) {
    for (int k = 0; k < 24; k++) {
        volatile uint8_t v = ev_buf[(size_t)k * ZF_PAGE_SIZE];
        (void)v;
    }
    zf_barrier();
}

enum res_mode {
    MODE_L1 = 0,
    MODE_L2_EVICT = 1,
    MODE_SMT1 = 2,
    MODE_L3_OTHER = 3,
    MODE_DRAM = 4,
};

static void run_latency_histogram(int main_core, int target_core, enum res_mode mode,
                                  const char *label, uint8_t *ev_buf,
                                  int samples, FILE *hist_fp) {
    (void)main_core;
    uint8_t *buf = (uint8_t *)mmap(NULL, 16 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                   MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (buf == MAP_FAILED) { perror("mmap"); exit(1); }
    memset(buf, 0x33, 16 * ZF_PAGE_SIZE);

    helper_ctx_t ctx = {0};
    pthread_t th;
    int use_thread = (mode == MODE_SMT1 || mode == MODE_L3_OTHER) && (target_core >= 0);
    if (use_thread) {
        ctx.helper_core = target_core;
        ctx.buf = buf;
        ctx.train_step = 1;
        ctx.stride = 1;
        pthread_create(&th, NULL, helper_worker, &ctx);
        usleep(5000);
    }

    uint64_t lats[256];
    if (samples > 256) samples = 256;
    for (int i = 0; i < samples; i++) {
        zf_clflush(buf);
        zf_barrier();
        zf_delay_cycles(5000);
        if (mode == MODE_L1) {
            volatile uint8_t v = buf[0];
            (void)v;
            zf_barrier();
        } else if (mode == MODE_L2_EVICT) {
            volatile uint8_t v = buf[0];
            (void)v;
            zf_barrier();
            evict_l1_set0_to_l2(ev_buf);
        } else if (use_thread) {
            invoke_helper(&ctx, 1);
            zf_delay_cycles(2000);
        }
        lats[i] = zf_time_load(buf);
        if (hist_fp) {
            fprintf(hist_fp, "%s,%lu\n", label, (unsigned long)lats[i]);
        }
    }

    if (use_thread) {
        atomic_store_explicit(&ctx.cmd, -1, memory_order_release);
        pthread_join(th, NULL);
    }

    qsort(lats, (size_t)samples, sizeof(uint64_t), zf_cmp_u64);
    printf("HIST,%s,p10=%lu,median=%lu,p90=%lu\n",
           label,
           (unsigned long)lats[samples / 10],
           (unsigned long)lats[samples / 2],
           (unsigned long)lats[(samples * 9) / 10]);

    munmap(buf, 16 * ZF_PAGE_SIZE);
}

static void run_residency_trigger(int main_core, int target_core, enum res_mode mode,
                                  const char *label, uint8_t *ev_buf,
                                  zf_load_fn_t train_fn, uint64_t threshold, int trials) {
    (void)main_core;
    const int train_step = 4;
    const int stride = 3;
    const int probe_page = train_step * stride; /* page 12 */
    int hits = 0;
    uint64_t probe_lats[64];
    if (trials > 64) trials = 64;

    for (int t = 0; t < trials; t++) {
        uint8_t *buf = (uint8_t *)mmap(NULL, 64 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                       MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
        if (buf == MAP_FAILED) { perror("mmap"); exit(1); }
        memset(buf, 0x55, 64 * ZF_PAGE_SIZE);

        helper_ctx_t ctx = {0};
        pthread_t th;
        int use_thread = (mode == MODE_SMT1 || mode == MODE_L3_OTHER) && (target_core >= 0);
        if (use_thread) {
            ctx.helper_core = target_core;
            ctx.buf = buf;
            ctx.train_step = train_step;
            ctx.stride = stride;
            pthread_create(&th, NULL, helper_worker, &ctx);
            usleep(1000);
        }

        for (int i = 0; i < 32; i++) zf_clflush(buf + (size_t)i * ZF_PAGE_SIZE);
        zf_barrier();
        zf_delay_cycles(8000);

        /* Ensure probe_page stays strictly flushed in DRAM BEFORE warming L1D
         * so MODE_L1 executes train_fn immediately after L1 fill (zero idle gap). */
        zf_clflush(buf + (size_t)probe_page * ZF_PAGE_SIZE);
        zf_barrier();
        zf_delay_cycles(4000);

        static const int perm4[4] = {2, 0, 3, 1};
        if (mode == MODE_L1) {
            for (int i = 0; i < train_step; i++) {
                int idx = perm4[i];
                volatile uint8_t v = buf[(size_t)(idx * stride) * ZF_PAGE_SIZE];
                (void)v;
                zf_mfence();
            }
            zf_barrier();
        } else if (mode == MODE_L2_EVICT) {
            for (int i = 0; i < train_step; i++) {
                int idx = perm4[i];
                volatile uint8_t v = buf[(size_t)(idx * stride) * ZF_PAGE_SIZE];
                (void)v;
                zf_mfence();
            }
            zf_barrier();
            evict_l1_set0_to_l2(ev_buf);
            zf_delay_cycles(4000);
        } else if (use_thread) {
            invoke_helper(&ctx, 1);
            zf_delay_cycles(3000);
        }

        for (volatile int i = 0; i < train_step; i++) {
            train_fn(buf + (size_t)(i * stride) * ZF_PAGE_SIZE);
            zf_mfence();
        }
        zf_barrier();
        zf_delay_cycles(10000);

        uint64_t dt = zf_time_load(buf + (size_t)probe_page * ZF_PAGE_SIZE);
        probe_lats[t] = dt;
        if (dt < threshold) hits++;

        if (use_thread) {
            atomic_store_explicit(&ctx.cmd, -1, memory_order_release);
            pthread_join(th, NULL);
        }
        munmap(buf, 64 * ZF_PAGE_SIZE);
    }

    qsort(probe_lats, (size_t)trials, sizeof(uint64_t), zf_cmp_u64);
    printf("TRIGGER,%s,hits=%d,trials=%d,median_probe=%lu\n",
           label, hits, trials, (unsigned long)probe_lats[trials / 2]);
}

static void run_smt_isolation(int smt_core, zf_load_fn_t train_fn,
                              uint64_t threshold, int trials) {
    const int stride = 3;
    const int probe_page = 4 * stride;
    int same_hits = 0, cross_hits = 0;

    for (int t = 0; t < trials; t++) {
        /* 1. Same-SMT control */
        {
            uint8_t *buf = (uint8_t *)mmap(NULL, 64 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                           MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
            if (buf == MAP_FAILED) { perror("mmap"); exit(1); }
            memset(buf, 0x66, 64 * ZF_PAGE_SIZE);
            for (int i = 0; i < 32; i++) zf_clflush(buf + (size_t)i * ZF_PAGE_SIZE);
            zf_barrier();
            zf_delay_cycles(8000);
            for (volatile int i = 0; i < 3; i++) {
                train_fn(buf + (size_t)(i * stride) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            train_fn(buf + (size_t)(3 * stride) * ZF_PAGE_SIZE);
            zf_barrier();
            zf_delay_cycles(10000);
            if (zf_time_load(buf + (size_t)probe_page * ZF_PAGE_SIZE) < threshold) same_hits++;
            munmap(buf, 64 * ZF_PAGE_SIZE);
        }

        /* 2. Cross-SMT test: train 0,3,6 on main_core, trigger 9 on smt_core */
        {
            uint8_t *buf = (uint8_t *)mmap(NULL, 64 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                           MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
            if (buf == MAP_FAILED) { perror("mmap"); exit(1); }
            memset(buf, 0x66, 64 * ZF_PAGE_SIZE);

            helper_ctx_t ctx = {0};
            ctx.helper_core = smt_core;
            ctx.buf = buf;
            ctx.stride = stride;
            ctx.fn = train_fn;
            pthread_t th;
            pthread_create(&th, NULL, helper_worker, &ctx);
            usleep(1000);

            for (int i = 0; i < 32; i++) zf_clflush(buf + (size_t)i * ZF_PAGE_SIZE);
            zf_barrier();
            zf_delay_cycles(8000);

            for (volatile int i = 0; i < 3; i++) {
                train_fn(buf + (size_t)(i * stride) * ZF_PAGE_SIZE);
                zf_mfence();
            }
            zf_barrier();
            invoke_helper(&ctx, 2);
            zf_delay_cycles(10000);

            if (zf_time_load(buf + (size_t)probe_page * ZF_PAGE_SIZE) < threshold) cross_hits++;

            atomic_store_explicit(&ctx.cmd, -1, memory_order_release);
            pthread_join(th, NULL);
            munmap(buf, 64 * ZF_PAGE_SIZE);
        }
    }

    printf("SMT_ISOLATION,same_smt_hits=%d,cross_smt_hits=%d,trials=%d\n",
           same_hits, cross_hits, trials);
}

int main(int argc, char **argv) {
    int main_core = 1;
    int smt_core = -1;
    int other_core = 2;
    int trials = 25;
    const char *hist_path = NULL;
    int opt;

    while ((opt = getopt(argc, argv, "c:s:o:n:f:h")) != -1) {
        switch (opt) {
        case 'c': main_core = atoi(optarg); break;
        case 's': smt_core = atoi(optarg); break;
        case 'o': other_core = atoi(optarg); break;
        case 'n': trials = atoi(optarg); break;
        case 'f': hist_path = optarg; break;
        default:
            fprintf(stderr, "Usage: %s -c <core0> -s <smt1> -o <other_core> [-n trials] [-f hist.csv]\n", argv[0]);
            return 0;
        }
    }

    if (zf_pin_core(main_core) != 0) return 1;

    uint8_t *ev_buf = (uint8_t *)mmap(NULL, 64 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                      MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (ev_buf == MAP_FAILED) { perror("mmap ev_buf"); return 1; }
    memset(ev_buf, 0x11, 64 * ZF_PAGE_SIZE);
    zf_cal_t cal = zf_calibrate_threshold(ev_buf);

    uint8_t *code = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (code == MAP_FAILED) { perror("mmap code"); munmap(ev_buf, 64 * ZF_PAGE_SIZE); return 1; }
    memset(code, 0x90, ZF_PAGE_SIZE);
    zf_load_fn_t train_fn = zf_place_gadget(code, 0x100);

    printf("CALIBRATION,main_core=%d,smt_core=%d,other_core=%d,l1_hit=%lu,dram_miss=%lu,threshold=%lu\n",
           main_core, smt_core, other_core,
           (unsigned long)cal.l1_hit_med,
           (unsigned long)cal.dram_miss_med,
           (unsigned long)cal.threshold);

    FILE *hist_fp = NULL;
    if (hist_path) {
        hist_fp = fopen(hist_path, "w");
        if (hist_fp) fprintf(hist_fp, "level,cycles\n");
    }

    /* Part 1: Cache-residency latency histograms */
    run_latency_histogram(main_core, main_core, MODE_L1, "L1_Hit", ev_buf, 128, hist_fp);
    run_latency_histogram(main_core, main_core, MODE_L2_EVICT, "L2_Hit", ev_buf, 128, hist_fp);
    if (smt_core >= 0) {
        run_latency_histogram(main_core, smt_core, MODE_SMT1, "Helper_SMT1", ev_buf, 128, hist_fp);
    }
    run_latency_histogram(main_core, other_core, MODE_L3_OTHER, "L3_OtherCore", ev_buf, 128, hist_fp);
    run_latency_histogram(main_core, -1, MODE_DRAM, "DRAM_Flushed", ev_buf, 128, hist_fp);
    if (hist_fp) fclose(hist_fp);

    /* Part 2: Prefetcher trigger vs. cache residency */
    run_residency_trigger(main_core, main_core, MODE_L1, "L1_Hit", ev_buf, train_fn, cal.threshold, trials);
    run_residency_trigger(main_core, main_core, MODE_L2_EVICT, "L2_Hit", ev_buf, train_fn, cal.threshold, trials);
    if (smt_core >= 0) {
        run_residency_trigger(main_core, smt_core, MODE_SMT1, "Helper_SMT1", ev_buf, train_fn, cal.threshold, trials);
    }
    run_residency_trigger(main_core, other_core, MODE_L3_OTHER, "L3_OtherCore", ev_buf, train_fn, cal.threshold, trials);
    run_residency_trigger(main_core, -1, MODE_DRAM, "DRAM_Flushed", ev_buf, train_fn, cal.threshold, trials);

    /* Part 3: SMT prefetcher-state isolation */
    if (smt_core >= 0) {
        run_smt_isolation(smt_core, train_fn, cal.threshold, trials);
    }

    munmap(code, ZF_PAGE_SIZE);
    munmap(ev_buf, 64 * ZF_PAGE_SIZE);
    return 0;
}
