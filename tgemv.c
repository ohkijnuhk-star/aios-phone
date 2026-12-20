// tgemv.c — 三值（1.58-bit）GEMV microbenchmark for ARMv8.2-A NEON (no dotprod)
//
// 目标：在 OnePlus 6T (SDM845, Cortex-A75 @2.803GHz, 无 asimddp) 上把 decode 的
//       等效带宽从 llama.cpp armv8.0 通用后端的 3.1–3.9 GB/s 提到 8–10 GB/s。
//
// 权重格式（自定，与 llama.cpp 无关）：
//   - 三值 w ∈ {0, +1, -1}，2 bit 编码：0→0, 1→+1, 2→−1
//   - 每 64 个 trit 为一组 → 16 字节打包，**步长 16 交错**：
//       byte k (k=0..15) 的 bit[1:0] = trit[k]
//                         bit[3:2] = trit[k+16]
//                         bit[5:4] = trit[k+32]
//                         bit[7:6] = trit[k+48]
//     这样 (packed >> 2j) & 3 出来的 16 条 lane 正好对应 x[16j .. 16j+15]，
//     不需要任何跨步置换。
//   - 每行每组的 scale 这里先略（对带宽测量无影响；真接模型时每 16/32 组再乘）
//
// build: aarch64-linux-android29-clang -O3 -march=armv8.2-a+fp16 -fPIE -pie tgemv.c -o tgemv

#define _GNU_SOURCE

#include <arm_neon.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <sched.h>

#ifndef ROWS
#define ROWS 4096
#endif
#ifndef K
#define K 4096
#endif
#ifndef NTHREADS
#define NTHREADS 4
#endif

#define GROUP 64
#define GBYTES (GROUP / 4)          /* 16 bytes per group */

static uint8_t *W;                  /* ROWS * (K/4) */
static int8_t  *X;                  /* K */
static int32_t *Y;                  /* ROWS */

/* ---------- 参考实现（标量，仅用于校验） ---------- */
static int32_t ref_row(const uint8_t *w, const int8_t *x, int n) {
    int32_t acc = 0;
    int groups = n / GROUP;
    for (int g = 0; g < groups; g++) {
        const uint8_t *p = w + g * GBYTES;
        const int8_t *xg = x + g * GROUP;
        for (int k = 0; k < 16; k++) {
            uint8_t b = p[k];
            static const int8_t val[4] = {0, 1, -1, 0};
            acc += val[(b >> 0) & 3] * xg[k];
            acc += val[(b >> 2) & 3] * xg[k + 16];
            acc += val[(b >> 4) & 3] * xg[k + 32];
            acc += val[(b >> 6) & 3] * xg[k + 48];
        }
    }
    return acc;
}

/* ---------- NEON 内核：一行的一段（多个 group） ---------- */
static inline int32_t neon_row(const uint8_t *wp, const int8_t *xp, int groups) {
    static const int8_t TBL[16] = {0, 1, -1, 0, 0, 1, -1, 0, 0, 1, -1, 0, 0, 1, -1, 0};
    const int8x16_t T = vld1q_s8(TBL);
    const uint8x16_t M = vdupq_n_u8(3);

    int32x4_t total = vdupq_n_s32(0);

    for (int g = 0; g < groups; g++) {
        uint8x16_t v = vld1q_u8(wp + g * GBYTES);

        int8x16_t w0 = vqtbl1q_s8(T, vandq_u8(v, M));
        int8x16_t w1 = vqtbl1q_s8(T, vandq_u8(vshrq_n_u8(v, 2), M));
        int8x16_t w2 = vqtbl1q_s8(T, vandq_u8(vshrq_n_u8(v, 4), M));
        int8x16_t w3 = vqtbl1q_s8(T, vandq_u8(vshrq_n_u8(v, 6), M));

        const int8_t *xg = xp + g * GROUP;

        int8x16_t x0 = vld1q_s8(xg);       /* trit 0..15   */
        int8x16_t x1 = vld1q_s8(xg + 16);  /* trit 16..31  */
        int8x16_t x2 = vld1q_s8(xg + 32);  /* trit 32..47  */
        int8x16_t x3 = vld1q_s8(xg + 48);  /* trit 48..63  */

        int16x8_t a0 = vmull_s8(vget_low_s8(w0),  vget_low_s8(x0));
        a0 = vmlal_s8(a0, vget_high_s8(w0), vget_high_s8(x0));
        int16x8_t a1 = vmull_s8(vget_low_s8(w1),  vget_low_s8(x1));
        a1 = vmlal_s8(a1, vget_high_s8(w1), vget_high_s8(x1));
        int16x8_t a2 = vmull_s8(vget_low_s8(w2),  vget_low_s8(x2));
        a2 = vmlal_s8(a2, vget_high_s8(w2), vget_high_s8(x2));
        int16x8_t a3 = vmull_s8(vget_low_s8(w3),  vget_low_s8(x3));
        a3 = vmlal_s8(a3, vget_high_s8(w3), vget_high_s8(x3));

        int16x8_t s = vaddq_s16(vaddq_s16(a0, a1), vaddq_s16(a2, a3));
        total = vpadalq_s16(total, s);     /* int16 → int32 累加 */
    }
    return vaddvq_s32(total);
}

/* ---------- 线程 ---------- */
typedef struct { int tid; int nthr; } arg_t;

static int g_pin = 1;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static void pin_to(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof(set), &set);
}

static volatile int g_stop = 0;
static unsigned long long g_bytes = 0;

static long read_freq(int cpu) {
    char p[128];
    snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    long v = -1;
    if (fscanf(f, "%ld", &v) != 1) v = -1;
    fclose(f);
    return v;
}

/* 常驻线程：循环跑自己那段 row，直到 g_stop，累计读过的字节数 */
static void *worker(void *p) {
    arg_t *a = (arg_t *)p;
    if (g_pin) pin_to(4 + (a->tid & 3));   /* SDM845: cpu4-7 是 A75 大核 */
    int r0 = (int)((long)ROWS * a->tid / a->nthr);
    int r1 = (int)((long)ROWS * (a->tid + 1) / a->nthr);
    int groups = K / GROUP;
    const size_t rowbytes = (size_t)(K / 4);
    unsigned long long local = 0;
    while (!g_stop) {
        for (int r = r0; r < r1; r++) {
            Y[r] = neon_row(W + (size_t)r * rowbytes, X, groups);
        }
        local += (unsigned long long)(r1 - r0) * rowbytes;
    }
    __atomic_fetch_add(&g_bytes, local, __ATOMIC_RELAXED);
    return NULL;
}

static void *worker_once(void *p);

static void run_once(int nthr) {
    pthread_t th[16];
    arg_t args[16];
    for (int i = 0; i < nthr; i++) {
        args[i].tid = i; args[i].nthr = nthr;
        pthread_create(&th[i], NULL, worker_once, &args[i]);
    }
    for (int i = 0; i < nthr; i++) pthread_join(th[i], NULL);
}

static void *worker_once(void *p) {
    arg_t *a = (arg_t *)p;
    if (g_pin) pin_to(4 + (a->tid & 3));
    int r0 = (int)((long)ROWS * a->tid / a->nthr);
    int r1 = (int)((long)ROWS * (a->tid + 1) / a->nthr);
    int groups = K / GROUP;
    for (int r = r0; r < r1; r++) {
        Y[r] = neon_row(W + (size_t)r * (K / 4), X, groups);
    }
    return NULL;
}

int main(int argc, char **argv) {
    int nthr = NTHREADS;
    if (argc > 1) nthr = atoi(argv[1]);
    if (argc > 2) g_pin = atoi(argv[2]);
    if (nthr < 1) nthr = 1;
    if (nthr > 16) nthr = 16;

    size_t wbytes = (size_t)ROWS * (K / 4);
    if (posix_memalign((void **)&W, 64, wbytes) ||
        posix_memalign((void **)&X, 64, K) ||
        posix_memalign((void **)&Y, 64, (size_t)ROWS * sizeof(int32_t))) {
        printf("alloc failed\n"); return 1;
    }

    uint32_t s = 123456789u;
    for (size_t i = 0; i < wbytes; i++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; W[i] = (uint8_t)(s & 0xFF); }
    for (int i = 0; i < K; i++)         { s ^= s << 13; s ^= s >> 17; s ^= s << 5; X[i] = (int8_t)((int)(s % 200) - 100); }

    /* 校验前 8 行 */
    run_once(nthr);
    int bad = 0;
    for (int r = 0; r < 8; r++) {
        int32_t ref = ref_row(W + (size_t)r * (K / 4), X, K);
        if (ref != Y[r]) { printf("MISMATCH row %d: neon=%d ref=%d\n", r, Y[r], ref); bad++; }
    }
    printf("rows=%d K=%d threads=%d pin=%d  weights=%.2f MB  check=%s\n",
           ROWS, K, nthr, g_pin, wbytes / 1048576.0, bad ? "FAIL" : "OK");
    if (bad) return 2;

    /* 常驻线程：预热 1s 后重置计数，再量 3s —— 线程创建开销不在计时窗口里 */
    pthread_t th[16];
    arg_t args[16];
    g_stop = 0;
    g_bytes = 0;
    for (int i = 0; i < nthr; i++) {
        args[i].tid = i; args[i].nthr = nthr;
        pthread_create(&th[i], NULL, worker, &args[i]);
    }
    struct timespec ts = {1, 0};
    nanosleep(&ts, NULL);
    __atomic_store_n(&g_bytes, 0, __ATOMIC_RELAXED);
    long f_before = read_freq(4);
    double t0 = now_ms();
    ts.tv_sec = 3; ts.tv_nsec = 0;
    nanosleep(&ts, NULL);
    double t1 = now_ms();
    long f_after = read_freq(4);
    g_stop = 1;
    for (int i = 0; i < nthr; i++) pthread_join(th[i], NULL);

    double dt = (t1 - t0) / 1000.0;
    double bytes = (double)__atomic_load_n(&g_bytes, __ATOMIC_RELAXED);
    double bw = bytes / dt / 1e9;
    double gw = bw * 1e9 * 4.0 / 1e9;      /* 4 trit/byte */
    printf("实测 %.2f s  %.2f GB/s  %.2f G weight/s   cpu4 主频 %ld→%ld kHz\n",
           dt, bw, gw, f_before, f_after);
    printf("换算：4B 模型(949.5MB) → %.2f tok/s | 2B(546.7MB) → %.2f tok/s\n",
           bw * 1e9 / (949.5 * 1048576.0), bw * 1e9 / (546.7 * 1048576.0));
    return 0;
}
