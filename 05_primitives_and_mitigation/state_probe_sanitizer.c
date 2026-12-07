/*
 * Experiment 5B: Cross-Process Prefetcher State Persistence (Invalidate+Probe)
 *                & Software Context-Switch Sanitizer Evaluation
 *
 * Uses two separate OS processes (Process A and Process B via fork()), pinned
 * to the same physical core and synchronized via lightweight sched_yield(),
 * with completely disjoint MAP_PRIVATE data buffers and distinct CoW physical
 * code pages (zero shared data, zero pagemap):
 *
 *   1. Blind Cross-Process PageSweep: Process A locates an offset on its private
 *      code page that collides with Process B's private load using only
 *      Invalidate+Probe timing feedback (no /proc/self/pagemap or root needed).
 *   2. Alternating-Bit Trace: Transmits a 32-step alternating bit sequence
 *      (0, 1, 0, 1, ...) across the OS process boundary via Invalidate+Probe.
 *   3. Software Sanitizer Evaluation:
 *      (a) Target-set sanitizer sweep (k = 0, 1, 2, 3, 4 distinct-IPA cache-miss
 *          loads at the boundary) confirming the exact 3-way LRU cliff at k = 3
 *          (accuracy drops from ~100% to ~50% random guessing).
 *      (b) Blind full-table cross-process sanitizer (k = 96 = 3 ways x
 *          32 sets across Zen 3/4/5) executed inside Process B with zero
 *          knowledge of Process A's IPA hash or set index.
 */

#include "../include/zenfetch.h"
#include <getopt.h>
#include <stdatomic.h>
#include <sys/wait.h>
#include <time.h>

enum {
    CMD_SKIP_LOAD  = 0,
    CMD_EXEC_LOAD  = 1,
    CMD_RELOCATE_B = 2
};

typedef struct {
    atomic_int turn; /* 0 = Process A, 1 = Process B */
    atomic_int stop;
    uint8_t cmd;
    uint8_t sanitize_all96; /* 0 = off, 1 = execute blind 96-load all-32-set sanitizer */
    size_t b_load_off;
    uint64_t san_cycles;
} ipc_ctrl_t;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void warm_and_flush_slice(uint8_t *p) {
    for (int i = 0; i < 16; i++) {
        (void)*(volatile uint8_t *)(p + (size_t)i * ZF_PAGE_SIZE + 2048);
        zf_clflush(p + (size_t)i * ZF_PAGE_SIZE);
    }
    zf_barrier();
    zf_delay_cycles(4000);
}

static void fill_half_and_evictors(uint8_t *page, int half, int phase, size_t *out_ev_base) {
    memset(page, 0x90, ZF_PAGE_SIZE);
    size_t start = (half == 0) ? 0 : 0x800;
    size_t end   = (half == 0) ? 0x800 : (ZF_PAGE_SIZE - 3);
    size_t ev_base = (half == 0) ? 0xa00 : 0x200;

    for (size_t off = start + (size_t)phase; off < end; off += 4) {
        if (off + 4 <= ZF_PAGE_SIZE) {
            memcpy(page + off, ZF_LOAD_RET_GADGET, 4);
        }
    }
    for (int j = 0; j < 8; j++) {
        size_t low5 = (size_t)(phase + j * 4);
        for (int w = 0; w < 4; w++) {
            size_t eoff = ev_base + (size_t)w * 0x40 + low5;
            memcpy(page + eoff, ZF_LOAD_RET_GADGET, 4);
        }
    }
    __builtin___clear_cache((char *)page, (char *)(page + ZF_PAGE_SIZE));
    zf_cpuid_serialize();
    *out_ev_base = ev_base;
}

static void run_child_process(int core, ipc_ctrl_t *ctrl,
                              uint8_t *b_code, size_t init_load_off) {
    if (zf_pin_core(core) != 0) _exit(1);

    memset(b_code, 0x90, ZF_PAGE_SIZE);
    zf_load_fn_t b_load = zf_place_gadget(b_code, init_load_off);

    /* Blind all-32-set sanitizer page (3 ways x 32 sets = 96 non-overlapping loads in 4 KB) */
    uint8_t *allset_code = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE,
                                           PROT_READ | PROT_WRITE | PROT_EXEC,
                                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (allset_code == MAP_FAILED) _exit(2);
    memset(allset_code, 0x90, ZF_PAGE_SIZE);
    zf_load_fn_t allset_fns[96];
    for (int s = 0; s < 32; s++) {
        for (int w = 0; w < 3; w++) {
            size_t off = (size_t)s * 128 + (size_t)w * 32 + (size_t)s;
            allset_fns[s * 3 + w] = zf_place_gadget(allset_code, off);
        }
    }

    uint8_t *b_data = (uint8_t *)mmap(NULL, 48 * ZF_PAGE_SIZE, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (b_data == MAP_FAILED) _exit(3);
    memset(b_data, 0x33, 48 * ZF_PAGE_SIZE);
    for (int i = 0; i < 48; i++) {
        (void)*(volatile uint8_t *)(b_data + (size_t)i * ZF_PAGE_SIZE + 2048);
    }
    zf_barrier();

    uint8_t *target_line = b_data + 2 * ZF_PAGE_SIZE;

    atomic_store_explicit(&ctrl->turn, 0, memory_order_release);
    sched_yield();

    while (1) {
        while (atomic_load_explicit(&ctrl->turn, memory_order_acquire) != 1) {
            if (atomic_load_explicit(&ctrl->stop, memory_order_acquire)) goto done;
            sched_yield();
        }
        if (atomic_load_explicit(&ctrl->stop, memory_order_acquire)) goto done;

        uint8_t cmd = ctrl->cmd;
        uint8_t do_san96 = ctrl->sanitize_all96;

        if (cmd == CMD_RELOCATE_B) {
            memset(b_code, 0x90, ZF_PAGE_SIZE);
            b_load = zf_place_gadget(b_code, ctrl->b_load_off);
            ctrl->san_cycles = 0;
        } else {
            uint64_t san_cyc = 0;
            if (do_san96) {
                static const size_t cl_offs[3] = {0, 1024, 2560};
                for (int i = 0; i < 32; i++) {
                    for (int cl = 0; cl < 3; cl++) {
                        zf_clflush(b_data + (size_t)(10 + i) * ZF_PAGE_SIZE + cl_offs[cl]);
                    }
                }
                zf_barrier();
                zf_delay_cycles(3000);
                uint64_t t0 = zf_rdpru();
                for (int idx = 0; idx < 96; idx++) {
                    int pg = 10 + (idx % 32);
                    int cl = idx / 32;
                    allset_fns[idx](b_data + (size_t)pg * ZF_PAGE_SIZE + cl_offs[cl]);
                    zf_mfence();
                }
                zf_lfence();
                san_cyc = zf_rdpru() - t0;
            }
            ctrl->san_cycles = san_cyc;

            /* Balanced clflush + delay in BOTH branches so ONLY b_load differs */
            zf_clflush(target_line);
            zf_barrier();
            zf_delay_cycles(3000);
            if (cmd == CMD_EXEC_LOAD) {
                zf_lfence(); /* Prevent branch misprediction from transiently invoking b_load on CMD_SKIP_LOAD */
                b_load(target_line);
                zf_mfence();
            }
        }

        zf_barrier();
        atomic_store_explicit(&ctrl->turn, 0, memory_order_release);
        sched_yield();
    }

done:
    munmap(b_data, 48 * ZF_PAGE_SIZE);
    munmap(allset_code, ZF_PAGE_SIZE);
    _exit(0);
}

static uint64_t probe_once(zf_load_fn_t a_load, zf_load_fn_t ev_fns[4],
                           uint8_t *ev_data, zf_load_fn_t san_fns[4],
                           uint8_t *san_data, uint8_t *buf, size_t *cursor,
                           ipc_ctrl_t *ctrl, uint8_t cmd, int boundary_san_k,
                           uint64_t *out_san_cyc) {
    const int stride = 3;
    size_t sidx = ((*cursor)++) & 1U;
    uint8_t *p = buf + sidx * 16 * ZF_PAGE_SIZE;

    warm_and_flush_slice(p);
    for (int k = 0; k < 4; k++) {
        zf_clflush(ev_data + (size_t)k * 2 * ZF_PAGE_SIZE);
    }
    if (boundary_san_k > 0 && boundary_san_k <= 4 && san_data) {
        for (int k = 0; k < boundary_san_k; k++) {
            zf_clflush(san_data + (size_t)k * 2 * ZF_PAGE_SIZE);
        }
    }
    zf_barrier();
    zf_delay_cycles(3000);

    /* Reset target set cleanly before priming */
    for (int k = 0; k < 4; k++) {
        ev_fns[k](ev_data + (size_t)k * 2 * ZF_PAGE_SIZE);
        zf_mfence();
    }
    zf_barrier();
    zf_delay_cycles(1500);

    /* Stage 1 (Prime): 3 strided misses (pages 0, 3, 6) */
    for (volatile int i = 0; i < 3; i++) {
        zf_call_gadget_nospec(a_load, p + (size_t)(i * stride) * ZF_PAGE_SIZE);
        zf_mfence();
    }
    zf_barrier();

    /* Stage 2 (Switch to Process B via sched_yield) */
    ctrl->cmd = cmd;
    ctrl->sanitize_all96 = (boundary_san_k == 96) ? 1 : 0;
    atomic_store_explicit(&ctrl->turn, 1, memory_order_release);
    while (atomic_load_explicit(&ctrl->turn, memory_order_acquire) != 0) {
        sched_yield();
    }

    uint64_t san_cyc = (boundary_san_k == 96) ? ctrl->san_cycles : 0;

    /* Optional boundary sanitizer: k in 1..4 distinct-IPA same-set cache-miss loads
     * executed immediately on return across the context-switch boundary */
    if (boundary_san_k > 0 && boundary_san_k <= 4 && san_fns && san_data) {
        zf_barrier();
        uint64_t t0 = zf_rdpru();
        for (int k = 0; k < boundary_san_k; k++) {
            san_fns[k](san_data + (size_t)k * 2 * ZF_PAGE_SIZE);
            zf_mfence();
        }
        zf_lfence();
        san_cyc = zf_rdpru() - t0;
    }
    if (out_san_cyc) *out_san_cyc = san_cyc;

    /* Stage 3 (Probe): 4th strided load (page 9) and time page 12 */
    zf_barrier();
    zf_call_gadget_nospec(a_load, p + (size_t)(3 * stride) * ZF_PAGE_SIZE);
    zf_barrier();
    zf_delay_cycles(8000);

    return zf_time_load(p + (size_t)(4 * stride) * ZF_PAGE_SIZE);
}

static void prescreen_quiet_sets(uint8_t *a_code, uint8_t *ev_data, uint8_t *san_data,
                                 uint8_t *buf, size_t *cursor, ipc_ctrl_t *ctrl,
                                 uint64_t threshold, uint8_t quiet[32]) {
    /* A 3-way LRU set has 0 kernel misses across sched_yield() iff an entry
     * survives sched_yield() PLUS 2 additional same-set cache-miss loads.
     * In such a zero-noise set, a single non-colliding Process B load can NEVER
     * evict Process A's entry via LRU -> only an exact 12-bit IPA hash match
     * (triggering C2 invalidation) causes misses during blind PageSweep, AND
     * the sanitizer sweep exhibits the exact k=2 -> k=3 LRU cliff. */
    for (int s = 0; s < 32; s++) {
        memset(a_code, 0x90, ZF_PAGE_SIZE);
        zf_load_fn_t fa = zf_place_gadget(a_code, 0x100 + (size_t)s);
        zf_load_fn_t ev[4], san[4];
        for (int w = 0; w < 4; w++) {
            ev[w]  = zf_place_gadget(a_code, 0xa00 + (size_t)w * 0x40 + (size_t)s);
            san[w] = zf_place_gadget(a_code, 0xc00 + (size_t)w * 0x40 + (size_t)s);
        }
        int hits = 0;
        for (int r = 0; r < 6; r++) {
            if (probe_once(fa, ev, ev_data, san, san_data, buf, cursor, ctrl, CMD_SKIP_LOAD, 2, NULL) < threshold) {
                hits++;
            }
        }
        quiet[s] = (hits >= 5) ? 1 : 0;
    }
}

static int find_colliding_offset_blind(uint8_t *a_code, uint8_t *ev_data,
                                       uint8_t *buf, size_t *cursor,
                                       ipc_ctrl_t *ctrl, uint64_t threshold,
                                       const uint8_t quiet[32], int *out_tested) {
    int tested = 0;
    for (int half = 0; half < 2; half++) {
        size_t start = (half == 0) ? 0 : 0x800;
        size_t end   = (half == 0) ? 0x800 : (ZF_PAGE_SIZE - 3);
        for (int phase = 0; phase < 4; phase++) {
            size_t ev_base = 0;
            fill_half_and_evictors(a_code, half, phase, &ev_base);

            for (size_t off = start + (size_t)phase; off < end; off += 4) {
                size_t low5 = off & 0x1fU;
                if (!quiet[low5]) continue;

                tested++;
                zf_load_fn_t cand = (zf_load_fn_t)(a_code + off);
                zf_load_fn_t ev_fns[4];
                for (int w = 0; w < 4; w++) {
                    ev_fns[w] = (zf_load_fn_t)(a_code + ev_base + (size_t)w * 0x40 + low5);
                }

                int misses = 0;
                for (int r = 0; r < 2; r++) {
                    if (probe_once(cand, ev_fns, ev_data, NULL, NULL, buf, cursor, ctrl, CMD_EXEC_LOAD, 0, NULL) >= threshold) {
                        misses++;
                    }
                }
                if (misses == 2) {
                    int skip_hits = 0, exec_misses = 0;
                    for (int r = 0; r < 12; r++) {
                        uint8_t c1 = (r & 1) ? CMD_EXEC_LOAD : CMD_SKIP_LOAD;
                        uint8_t c2 = (r & 1) ? CMD_SKIP_LOAD : CMD_EXEC_LOAD;
                        uint64_t d1 = probe_once(cand, ev_fns, ev_data, NULL, NULL, buf, cursor, ctrl, c1, 0, NULL);
                        uint64_t d2 = probe_once(cand, ev_fns, ev_data, NULL, NULL, buf, cursor, ctrl, c2, 0, NULL);
                        if (c1 == CMD_SKIP_LOAD) {
                            if (d1 < threshold) skip_hits++;
                            if (d2 >= threshold) exec_misses++;
                        } else {
                            if (d2 < threshold) skip_hits++;
                            if (d1 >= threshold) exec_misses++;
                        }
                    }
                    if (skip_hits >= 11 && exec_misses >= 11) {
                        if (out_tested) *out_tested = tested;
                        return (int)off;
                    }
                }
            }
        }
    }
    if (out_tested) *out_tested = tested;
    return -1;
}

int main(int argc, char **argv) {
    int core = 8;
    int bits_per_k = 100;
    const char *trace_csv = NULL;
    int opt;

    while ((opt = getopt(argc, argv, "c:n:f:h")) != -1) {
        switch (opt) {
        case 'c': core = atoi(optarg); break;
        case 'n': bits_per_k = atoi(optarg); break;
        case 'f': trace_csv = optarg; break;
        default:
            fprintf(stderr, "Usage: %s -c <core> [-n bits_per_k] [-f invalidate_probe_trace.csv]\n", argv[0]);
            return 0;
        }
    }

    if (zf_pin_core(core) != 0) return 1;

    uint8_t *a_code = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE,
                                      PROT_READ | PROT_WRITE | PROT_EXEC,
                                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *b_code = (uint8_t *)mmap(NULL, ZF_PAGE_SIZE,
                                      PROT_READ | PROT_WRITE | PROT_EXEC,
                                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *a_buf = (uint8_t *)mmap(NULL, 32 * ZF_PAGE_SIZE,
                                     PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *ev_data = (uint8_t *)mmap(NULL, 16 * ZF_PAGE_SIZE,
                                       PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint8_t *san_data = (uint8_t *)mmap(NULL, 16 * ZF_PAGE_SIZE,
                                        PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    ipc_ctrl_t *ctrl = (ipc_ctrl_t *)mmap(NULL, ZF_PAGE_SIZE,
                                          PROT_READ | PROT_WRITE,
                                          MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (a_code == MAP_FAILED || b_code == MAP_FAILED || a_buf == MAP_FAILED ||
        ev_data == MAP_FAILED || san_data == MAP_FAILED || ctrl == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    memset(a_code, 0x90, ZF_PAGE_SIZE);
    memset(b_code, 0x90, ZF_PAGE_SIZE);
    memset(a_buf, 0x42, 32 * ZF_PAGE_SIZE);
    memset(ev_data, 0x5a, 16 * ZF_PAGE_SIZE);
    memset(san_data, 0x6b, 16 * ZF_PAGE_SIZE);
    atomic_init(&ctrl->turn, 1);
    atomic_init(&ctrl->stop, 0);

    zf_cal_t cal = zf_calibrate_threshold(a_buf);
    printf("CALIBRATION,core=%d,l1_hit=%lu,dram_miss=%lu,threshold=%lu\n",
           core, (unsigned long)cal.l1_hit_med,
           (unsigned long)cal.dram_miss_med, (unsigned long)cal.threshold);

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        run_child_process(core, ctrl, b_code, 0x100);
    }

    while (atomic_load_explicit(&ctrl->turn, memory_order_acquire) != 0) {
        sched_yield();
    }

    /* Resolve parent CoW AFTER fork() and pre-warm ev_data / san_data DTLB once */
    memset(a_code, 0x90, ZF_PAGE_SIZE);
    memset(a_buf, 0x42, 32 * ZF_PAGE_SIZE);
    memset(ev_data, 0x5a, 16 * ZF_PAGE_SIZE);
    memset(san_data, 0x6b, 16 * ZF_PAGE_SIZE);
    for (int k = 0; k < 4; k++) {
        (void)*(volatile uint8_t *)(ev_data + (size_t)k * 2 * ZF_PAGE_SIZE + 2048);
        (void)*(volatile uint8_t *)(san_data + (size_t)k * 2 * ZF_PAGE_SIZE + 2048);
    }

    /* Warm up kernel sched_yield() path so context switches hit L1D */
    for (int w = 0; w < 200; w++) {
        ctrl->cmd = CMD_SKIP_LOAD;
        ctrl->sanitize_all96 = 0;
        atomic_store_explicit(&ctrl->turn, 1, memory_order_release);
        while (atomic_load_explicit(&ctrl->turn, memory_order_acquire) != 0) sched_yield();
    }

    size_t cursor = 0;
    uint8_t quiet[32];
    int n_quiet = 0;
    for (int pass = 0; pass < 2 && n_quiet == 0; pass++) {
        prescreen_quiet_sets(a_code, ev_data, san_data, a_buf, &cursor, ctrl, cal.threshold, quiet);
        for (int s = 0; s < 32; s++) n_quiet += quiet[s];
    }
    if (n_quiet == 0) memset(quiet, 1, sizeof(quiet));

    /* Step 1: Blind Cross-Process PageSweep (zero pagemap, zero shared data)
     * Also verifies the discovered set has 0 background kernel misses at k=2 so
     * the subsequent sanitizer sweep cleanly exposes the exact 3-way LRU cliff
     * (k=0,1,2 -> ~100%, k=3,4,96 -> 50%). */
    int coll_off = -1;
    int tested = 0;
    double sweep_ms = 0.0;
    zf_load_fn_t a_load = NULL;
    zf_load_fn_t ev_fns[4], san_fns[4];
    for (int attempt = 0; attempt < 32 && coll_off < 0; attempt++) {
        if (attempt > 0) {
            ctrl->cmd = CMD_RELOCATE_B;
            ctrl->b_load_off = 0x100 + (size_t)attempt * 3;
            atomic_store_explicit(&ctrl->turn, 1, memory_order_release);
            while (atomic_load_explicit(&ctrl->turn, memory_order_acquire) != 0) sched_yield();
        }
        double t0 = now_ms();
        int cand_off = find_colliding_offset_blind(a_code, ev_data, a_buf,
                                                   &cursor, ctrl, cal.threshold, quiet, &tested);
        sweep_ms = now_ms() - t0;
        if (cand_off < 0) continue;

        memset(a_code, 0x90, ZF_PAGE_SIZE);
        a_load = zf_place_gadget(a_code, (size_t)cand_off);
        size_t ev_base  = (cand_off < 0x800) ? 0xa00 : 0x200;
        size_t san_base = (cand_off < 0x800) ? 0xc00 : 0x400;
        size_t low5 = (size_t)cand_off & 0x1fU;
        for (int w = 0; w < 4; w++) {
            ev_fns[w]  = zf_place_gadget(a_code, ev_base  + (size_t)w * 0x40 + low5);
            san_fns[w] = zf_place_gadget(a_code, san_base + (size_t)w * 0x40 + low5);
        }

        /* Re-warm kernel sched_yield path after sweep and verify clean k=2 survival */
        for (int w = 0; w < 64; w++) {
            ctrl->cmd = CMD_SKIP_LOAD;
            ctrl->sanitize_all96 = 0;
            atomic_store_explicit(&ctrl->turn, 1, memory_order_release);
            while (atomic_load_explicit(&ctrl->turn, memory_order_acquire) != 0) sched_yield();
        }
        int k2_hits = 0;
        for (int r = 0; r < 10; r++) {
            if (probe_once(a_load, ev_fns, ev_data, san_fns, san_data,
                           a_buf, &cursor, ctrl, CMD_SKIP_LOAD, 2, NULL) < cal.threshold) {
                k2_hits++;
            }
        }
        if (k2_hits >= 9) {
            coll_off = cand_off;
        }
    }

    if (coll_off < 0) {
        fprintf(stderr, "ERROR: Blind cross-process PageSweep did not locate a colliding offset.\n");
        atomic_store_explicit(&ctrl->stop, 1, memory_order_release);
        atomic_store_explicit(&ctrl->turn, 1, memory_order_release);
        waitpid(pid, NULL, 0);
        return 1;
    }

    printf("BLIND_COLLISION,found_off=0x%03x,offsets_tested=%d,elapsed_ms=%.2f\n",
           (unsigned)coll_off, tested, sweep_ms);
    fflush(stdout);

    /* Step 2: Alternating 32-step trace (k = 0) */
    FILE *tfp = trace_csv ? fopen(trace_csv, "w") : NULL;
    if (tfp) fprintf(tfp, "step,bit,probe_cycles,decoded_bit,correct\n");

    /* Re-warm after printf/fopen syscalls so step 0 starts in steady state */
    for (int w = 0; w < 4; w++) {
        (void)probe_once(a_load, ev_fns, ev_data, san_fns, san_data,
                         a_buf, &cursor, ctrl, CMD_SKIP_LOAD, 0, NULL);
    }

    int alt_correct = 0;
    const int alt_steps = 32;
    for (int step = 0; step < alt_steps; step++) {
        int bit = step & 1;
        uint8_t cmd = bit ? CMD_EXEC_LOAD : CMD_SKIP_LOAD;
        cursor = (size_t)((step >> 1) & 1);
        uint64_t dt = probe_once(a_load, ev_fns, ev_data, san_fns, san_data,
                                 a_buf, &cursor, ctrl, cmd, 0, NULL);
        int decoded = (dt >= cal.threshold) ? 1 : 0;
        int ok = (decoded == bit) ? 1 : 0;
        alt_correct += ok;
        if (tfp) fprintf(tfp, "%d,%d,%lu,%d,%d\n", step, bit, (unsigned long)dt, decoded, ok);
    }
    if (tfp) fclose(tfp);
    printf("ALT_TRACE,steps=%d,correct=%d,accuracy=%.2f\n",
           alt_steps, alt_correct, 100.0 * alt_correct / alt_steps);
    fflush(stdout);

    /* Step 3: Software Sanitizer Evaluation
     * k = 0, 1, 2, 3, 4 target-set flushing loads + k = 96 blind all-32-set flush. */
    for (int w = 0; w < 4; w++) {
        (void)probe_once(a_load, ev_fns, ev_data, san_fns, san_data,
                         a_buf, &cursor, ctrl, CMD_SKIP_LOAD, 0, NULL);
    }
    const int k_list[] = {0, 1, 2, 3, 4, 96};
    const int n_k = (int)(sizeof(k_list) / sizeof(k_list[0]));
    if (bits_per_k < 2) bits_per_k = 2;

    uint64_t *lat0 = (uint64_t *)malloc((size_t)bits_per_k * sizeof(uint64_t));
    uint64_t *lat1 = (uint64_t *)malloc((size_t)bits_per_k * sizeof(uint64_t));
    uint64_t *san_arr = (uint64_t *)malloc((size_t)bits_per_k * sizeof(uint64_t));
    if (!lat0 || !lat1 || !san_arr) {
        perror("malloc");
        atomic_store_explicit(&ctrl->stop, 1, memory_order_release);
        atomic_store_explicit(&ctrl->turn, 1, memory_order_release);
        waitpid(pid, NULL, 0);
        return 1;
    }

    for (int ki = 0; ki < n_k; ki++) {
        int k = k_list[ki];
        /* Re-warm after prior printf/fflush syscall so each k starts in steady state */
        for (int w = 0; w < 4; w++) {
            (void)probe_once(a_load, ev_fns, ev_data, san_fns, san_data,
                             a_buf, &cursor, ctrl, CMD_SKIP_LOAD, 0, NULL);
        }
        int n0 = 0, n1 = 0, correct = 0;
        int b0_hits = 0, b1_hits = 0;
        uint32_t rng = 0x12345678U ^ (uint32_t)(k * 997);

        for (int i = 0; i < bits_per_k; i++) {
            int bit;
            if (n0 >= bits_per_k / 2) {
                bit = 1;
            } else if (n1 >= bits_per_k / 2) {
                bit = 0;
            } else {
                rng = rng * 1664525U + 1013904223U;
                bit = (int)((rng >> 24) & 1U);
            }

            uint8_t cmd = bit ? CMD_EXEC_LOAD : CMD_SKIP_LOAD;
            uint64_t san_cyc = 0;
            uint64_t dt = probe_once(a_load, ev_fns, ev_data, san_fns, san_data,
                                     a_buf, &cursor, ctrl, cmd, k, &san_cyc);
            san_arr[i] = san_cyc;

            int decoded = (dt >= cal.threshold) ? 1 : 0;
            if (decoded == bit) correct++;
            if (bit == 0) {
                lat0[n0++] = dt;
                if (dt < cal.threshold) b0_hits++;
            } else {
                lat1[n1++] = dt;
                if (dt < cal.threshold) b1_hits++;
            }
        }

        qsort(lat0, (size_t)n0, sizeof(uint64_t), zf_cmp_u64);
        qsort(lat1, (size_t)n1, sizeof(uint64_t), zf_cmp_u64);
        qsort(san_arr, (size_t)bits_per_k, sizeof(uint64_t), zf_cmp_u64);

        printf("SANITIZER,k=%d,bits=%d,correct=%d,accuracy=%.2f,"
               "bit0_med=%lu,bit0_hits=%d/%d,bit1_med=%lu,bit1_hits=%d/%d,san_med_cycles=%lu\n",
               k, bits_per_k, correct, 100.0 * correct / bits_per_k,
               (unsigned long)lat0[n0 / 2], b0_hits, n0,
               (unsigned long)lat1[n1 / 2], b1_hits, n1,
               (unsigned long)san_arr[bits_per_k / 2]);
        fflush(stdout);
    }

    free(lat0);
    free(lat1);
    free(san_arr);

    atomic_store_explicit(&ctrl->stop, 1, memory_order_release);
    atomic_store_explicit(&ctrl->turn, 1, memory_order_release);
    waitpid(pid, NULL, 0);

    munmap(ctrl, ZF_PAGE_SIZE);
    munmap(san_data, 16 * ZF_PAGE_SIZE);
    munmap(ev_data, 16 * ZF_PAGE_SIZE);
    munmap(a_buf, 32 * ZF_PAGE_SIZE);
    munmap(b_code, ZF_PAGE_SIZE);
    munmap(a_code, ZF_PAGE_SIZE);
    return 0;
}
