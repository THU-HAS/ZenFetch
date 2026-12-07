/*
 * ZenFetch: Shared Microarchitectural Primitives
 *
 * Provides high-resolution timing (AMD RDPRU), cache line flushing,
 * core affinity, physical address lookup (/proc/self/pagemap),
 * 12-bit instruction-physical-address (IPA) hash utilities, and
 * executable load-and-ret gadget helpers for AMD Zen 3 / Zen 4 / Zen 5.
 */

#ifndef ZENFETCH_H
#define ZENFETCH_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define ZF_PAGE_SIZE 4096ULL
#define ZF_HUGE_2MB  (2ULL * 1024ULL * 1024ULL)

typedef uint64_t (*zf_load_fn_t)(void *);

/* 4-byte load-and-ret gadget: movq (%rdi), %rax ; ret */
static const uint8_t ZF_LOAD_RET_GADGET[4] = {0x48, 0x8b, 0x07, 0xc3};

/* --------------------------------------------------------------------------
 * Serialization & Timing (AMD RDPRU APERF counter, ECX=1)
 * -------------------------------------------------------------------------- */

static inline void zf_mfence(void) {
    asm volatile("mfence\n" ::: "memory");
}

static inline void zf_lfence(void) {
    asm volatile("lfence\n" ::: "memory");
}

static inline void zf_barrier(void) {
    asm volatile("mfence\nlfence\n" ::: "memory");
}

static inline void zf_cpuid_serialize(void) {
    uint32_t eax = 0, ebx, ecx, edx;
    asm volatile("cpuid"
                 : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                 :
                 : "memory");
}

static inline uint64_t zf_rdpru(void) {
    uint32_t lo, hi;
#ifdef ZF_USE_RDTSCP
    uint32_t aux;
    asm volatile("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux) :: "memory");
#else
    /* RDPRU with ECX=1 reads APERF (actual core clock cycles) on AMD Zen 2+ */
    asm volatile(".byte 0x0f, 0x01, 0xfd" : "=a"(lo), "=d"(hi) : "c"(1) : "memory");
#endif
    return ((uint64_t)hi << 32) | lo;
}

static inline void zf_delay_cycles(uint64_t cycles) {
    uint64_t start = zf_rdpru();
    while ((zf_rdpru() - start) < cycles) {
        /* busy wait */
    }
}

static inline void zf_clflush(const void *p) {
    asm volatile("clflush (%0)\n" :: "r"(p) : "memory");
}

static inline uint64_t zf_time_load(const void *p) {
    uint64_t t0, t1;
    zf_barrier();
    t0 = zf_rdpru();
    zf_lfence();
    asm volatile("movq (%0), %%rax\n" :: "r"(p) : "rax", "memory");
    zf_lfence();
    t1 = zf_rdpru();
    return t1 - t0;
}

/* --------------------------------------------------------------------------
 * Core Pinning
 * -------------------------------------------------------------------------- */

static inline int zf_pin_core(int core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        perror("sched_setaffinity");
        return -1;
    }
    return 0;
}

static inline int zf_pin_thread(int core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    int rc = pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    if (rc != 0) {
        errno = rc;
        perror("pthread_setaffinity_np");
        return -1;
    }
    return 0;
}

/* --------------------------------------------------------------------------
 * Physical Address Translation & 12-bit IPA Hash
 * -------------------------------------------------------------------------- */

static inline uint64_t zf_virt_to_phys(const void *va) {
    static int pagemap_fd = -1;
    static pid_t pagemap_pid = 0;
    pid_t cur_pid = getpid();
    if (pagemap_fd < 0 || pagemap_pid != cur_pid) {
        if (pagemap_fd >= 0) close(pagemap_fd);
        pagemap_fd = open("/proc/self/pagemap", O_RDONLY);
        pagemap_pid = cur_pid;
        if (pagemap_fd < 0) return 0;
    }
    uintptr_t addr = (uintptr_t)va;
    uint64_t entry = 0;
    off_t offset = (off_t)((addr / ZF_PAGE_SIZE) * sizeof(uint64_t));
    if (pread(pagemap_fd, &entry, sizeof(entry), offset) != (ssize_t)sizeof(entry)) {
        return 0;
    }
    if (!(entry & (1ULL << 63))) return 0; /* page not present */
    uint64_t pfn = entry & ((1ULL << 55) - 1);
    if (pfn == 0) return 0; /* CAP_SYS_ADMIN required for non-zero PFN */
    return (pfn << 12) | (addr & (ZF_PAGE_SIZE - 1));
}

/*
 * 12-bit XOR hash over disjoint 12-bit segments of the 48-bit IPA:
 *   H(IPA) = PA[11:0] ^ PA[23:12] ^ PA[35:24] ^ PA[47:36]
 */
static inline uint16_t zf_pa_hash(uint64_t pa) {
    return (uint16_t)(((pa >> 0) ^ (pa >> 12) ^ (pa >> 24) ^ (pa >> 36)) & 0xfffULL);
}

/*
 * Given a target IPA and the 4 KB-aligned physical base of an executable page,
 * returns the unique 12-bit page offset whose IPA hashes to zf_pa_hash(target_pa).
 */
static inline uint16_t zf_collision_offset(uint64_t target_pa, uint64_t page_base_pa) {
    uint16_t h_target = zf_pa_hash(target_pa);
    uint16_t h_hi = (uint16_t)(((page_base_pa >> 12) ^
                                (page_base_pa >> 24) ^
                                (page_base_pa >> 36)) & 0xfffULL);
    return (uint16_t)((h_target ^ h_hi) & 0xfffU);
}

/* --------------------------------------------------------------------------
 * Threshold Calibration (L1 Hit vs. DRAM Miss)
 * -------------------------------------------------------------------------- */

static int zf_cmp_u64(const void *a, const void *b) {
    uint64_t va = *(const uint64_t *)a;
    uint64_t vb = *(const uint64_t *)b;
    return (va > vb) - (va < vb);
}

typedef struct {
    uint64_t l1_hit_med;
    uint64_t dram_miss_med;
    uint64_t threshold;
} zf_cal_t;

static inline zf_cal_t zf_calibrate_threshold(uint8_t *buf) {
    const int N = 201;
    uint64_t hits[201], misses[201];
    for (int i = 0; i < N; i++) {
        (void)*(volatile uint8_t *)buf;
        zf_barrier();
        hits[i] = zf_time_load(buf);
        zf_clflush(buf);
        zf_barrier();
        zf_delay_cycles(4000);
        misses[i] = zf_time_load(buf);
    }
    qsort(hits, N, sizeof(uint64_t), zf_cmp_u64);
    qsort(misses, N, sizeof(uint64_t), zf_cmp_u64);

    zf_cal_t cal;
    cal.l1_hit_med = hits[N / 2];
    cal.dram_miss_med = misses[N / 2];
    /* Conservative threshold closer to L1/L2 hit boundary than DRAM miss */
    cal.threshold = cal.l1_hit_med + (cal.dram_miss_med - cal.l1_hit_med) / 3;
    if (cal.threshold < cal.l1_hit_med + 60) {
        cal.threshold = cal.l1_hit_med + 60;
    }
    return cal;
}

/* --------------------------------------------------------------------------
 * Executable Gadget & Prefetcher Reset Helpers
 * -------------------------------------------------------------------------- */

static inline zf_load_fn_t zf_place_gadget(uint8_t *exec_page, size_t offset) {
    memcpy(exec_page + offset, ZF_LOAD_RET_GADGET, sizeof(ZF_LOAD_RET_GADGET));
    __builtin___clear_cache((char *)(exec_page + offset),
                            (char *)(exec_page + offset + sizeof(ZF_LOAD_RET_GADGET)));
    zf_cpuid_serialize();
    return (zf_load_fn_t)(exec_page + offset);
}

/*
 * Speculation-safe indirect call (retpoline) to a load-and-ret gadget.
 * Prevents the indirect branch predictor (IBP/BTB) from transiently executing
 * a previously invoked colliding load gadget when probing non-colliding candidates.
 */
static inline void zf_call_gadget_nospec(zf_load_fn_t fn, void *arg) {
    asm volatile(
        "sub $128, %%rsp\n\t"
        "call 3f\n\t"
        "jmp 4f\n\t"
        "3:\n\t"
        "call 2f\n\t"
        "1: pause\n\t"
        "lfence\n\t"
        "jmp 1b\n\t"
        "2: mov %0, (%%rsp)\n\t"
        "lfence\n\t"
        "ret\n\t"
        "4:\n\t"
        "add $128, %%rsp\n\t"
        :
        : "r"(fn), "D"(arg)
        : "rax", "cc", "memory");
}

static inline void zf_clear_gadget(uint8_t *exec_page, size_t offset) {
    memset(exec_page + offset, 0x90, sizeof(ZF_LOAD_RET_GADGET));
    __builtin___clear_cache((char *)(exec_page + offset),
                            (char *)(exec_page + offset + sizeof(ZF_LOAD_RET_GADGET)));
    zf_cpuid_serialize();
}

#endif /* ZENFETCH_H */
