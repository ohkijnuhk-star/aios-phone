// tgemm.c — 三值 GEMM（prefill 批处理）+ 每组 scale，ARMv8.2-A NEON（无 dotprod）
//
// Y[r][b] = Σ_g scale[r][g] * Σ_{i∈g} W[r][i]*X[b][i]
//   W: 三值 2bit 打包，64 trit/组 = 16 字节，步长 16 交错（同 tgemv.c）
//   X: B × K int8；  scale: ROWS × (K/64) float32；  Y: ROWS × B float32
//
// 关键：权重每组只读一次，摊给 B 个 token —— 这就是 prefill 的提速来源。
//
// build: aarch64-linux-android29-clang -O3 -march=armv8.2-a -fPIE -pie tgemm.c -o tgemm
// run:   tgemm <B> <threads> [pin]

#define _GNU_SOURCE
#include <arm_neon.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <sched.h>
#include <math.h>

#ifndef ROWS
#define ROWS 8192
#endif
#ifndef K
#define K 4096
#endif
#define MAXB 16
#define GROUP 64
#define GBYTES (GROUP / 4)

static uint8_t *W;          /* ROWS * (K/4) */
static float   *S;          /* ROWS * (K/GROUP) */
static int8_t  *X;          /* MAXB * K */
static float   *Y;          /* ROWS * MAXB */

static int g_B = 1, g_pin = 1;
static volatile int g_stop = 0;
static unsigned long long g_bytes = 0;

static const int8_t TBL[16] = {0, 1, -1, 0, 0, 1, -1, 0, 0, 1, -1, 0, 0, 1, -1, 0};

/* ---------------- 参考实现 ---------------- */
static float ref_row(const uint8_t *w, const float *sc, int b) {
    int groups = K / GROUP;
    float acc = 0.f;
    const int8_t *xb = X + (size_t)b * K;
    for (int g = 0; g < groups; g++) {
        const uint8_t *p = w + g * GBYTES;
        const int8_t *xg = xb + g * GROUP;
        int isum = 0;
        for (int k = 0; k < 16; k++) {
            uint8_t byte = p[k];
            isum += TBL[(byte >> 0) & 3] * xg[k];
            isum += TBL[(byte >> 2) & 3] * xg[k + 16];
            isum += TBL[(byte >> 4) & 3] * xg[k + 32];
            isum += TBL[(byte >> 6) & 3] * xg[k + 48];
        }
        acc += sc[g] * (float)isum;
    }
    return acc;
}

/* ---------------- 核心：一行 × B token ---------------- */
static inline void row_batch(const uint8_t *wp, const float *sc, int B, float *out) {
    const int8x16_t T = vld1q_s8(TBL);
    const uint8x16_t M = vdupq_n_u8(3);
    const int groups = K / GROUP;

    float32x4_t a0[MAXB], a1[MAXB];
    for (int b = 0; b < B; b++) { a0[b] = vdupq_n_f32(0.f); a1[b] = vdupq_n_f32(0.f); }

    for (int g = 0; g < groups; g++) {
        uint8x16_t v = vld1q_u8(wp + g * GBYTES);
        int8x16_t w0 = vqtbl1q_s8(T, vandq_u8(v, M));
        int8x16_t w1 = vqtbl1q_s8(T, vandq_u8(vshrq_n_u8(v, 2), M));
        int8x16_t w2 = vqtbl1q_s8(T, vandq_u8(vshrq_n_u8(v, 4), M));
        int8x16_t w3 = vqtbl1q_s8(T, vshrq_n_u8(v, 6));
        float s = sc[g];

        for (int b = 0; b < B; b++) {
            const int8_t *xb = X + (size_t)b * K + g * GROUP;
            int8x16_t x0 = vld1q_s8(xb);
            int8x16_t x1 = vld1q_s8(xb + 16);
            int8x16_t x2 = vld1q_s8(xb + 32);
            int8x16_t x3 = vld1q_s8(xb + 48);

            int16x8_t s0 = vmull_s8(vget_low_s8(w0), vget_low_s8(x0));
            s0 = vmlal_s8(s0, vget_high_s8(w0), vget_high_s8(x0));
            int16x8_t s1 = vmull_s8(vget_low_s8(w1), vget_low_s8(x1));
            s1 = vmlal_s8(s1, vget_high_s8(w1), vget_high_s8(x1));
            int16x8_t s2 = vmull_s8(vget_low_s8(w2), vget_low_s8(x2));
            s2 = vmlal_s8(s2, vget_high_s8(w2), vget_high_s8(x2));
            int16x8_t s3 = vmull_s8(vget_low_s8(w3), vget_low_s8(x3));
            s3 = vmlal_s8(s3, vget_high_s8(w3), vget_high_s8(x3));

            int16x8_t sum = vaddq_s16(vaddq_s16(s0, s1), vaddq_s16(s2, s3));
            a0[b] = vmlaq_n_f32(a0[b], vcvtq_f32_s32(vmovl_s16(vget_low_s16(sum))), s);
            a1[b] = vmlaq_n_f32(a1[b], vcvtq_f32_s32(vmovl_s16(vget_high_s16(sum))), s);
        }
    }
    for (int b = 0; b < B; b++) {
        out[b] = vaddvq_f32(vaddq_f32(a0[b], a1[b]));
    }
}

/* ---------------- 线程 ---------------- */
typedef struct { int tid; int nthr; } arg_t;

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

static void *worker(void *p) {
    arg_t *a = (arg_t *)p;
    if (g_pin) pin_to(4 + (a->tid & 3));
    int r0 = (int)((long)ROWS * a->tid / a->nthr);
    int r1 = (int)((long)ROWS * (a->tid + 1) / a->nthr);
    int groups = K / GROUP;
    unsigned long long local = 0;
    while (!g_stop) {
        for (int r = r0; r < r1; r++) {
            row_batch(W + (size_t)r * (K / 4), S + (size_t)r * groups, g_B, Y + (size_t)r * MAXB);
        }
        local += (unsigned long long)(r1 - r0) * (K / 4);
    }
    __atomic_fetch_add(&g_bytes, local, __ATOMIC_RELAXED);
    return NULL;
}

/* 校验用：单线程算前 8 行 */
static void check_rows(void) {
    int groups = K / GROUP;
    for (int r = 0; r < 8; r++)
        row_batch(W + (size_t)r * (K / 4), S + (size_t)r * groups, g_B, Y + (size_t)r * MAXB);
}

int main(int argc, char **argv) {
    if (argc > 1) g_B = atoi(argv[1]);
    int nthr = argc > 2 ? atoi(argv[2]) : 4;
    if (argc > 3) g_pin = atoi(argv[3]);
    if (g_B < 1) g_B = 1;
    if (g_B > MAXB) g_B = MAXB;

    size_t wbytes = (size_t)ROWS * (K / 4);
    int groups = K / GROUP;
    if (posix_memalign((void **)&W, 64, wbytes) ||
        posix_memalign((void **)&S, 64, (size_t)ROWS * groups * sizeof(float)) ||
        posix_memalign((void **)&X, 64, (size_t)MAXB * K) ||
        posix_memalign((void **)&Y, 64, (size_t)ROWS * MAXB * sizeof(float))) {
        printf("alloc failed\n"); return 1;
    }

    uint32_t r = 123456789u;
    for (size_t i = 0; i < wbytes; i++) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; W[i] = (uint8_t)(r & 0xFF); }
    for (int i = 0; i < (int)ROWS * groups; i++) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; S[i] = 0.001f + (r % 1000) * 1e-6f; }
    for (size_t i = 0; i < (size_t)MAXB * K; i++) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; X[i] = (int8_t)((int)(r % 200) - 100); }

    /* 校验前 8 行的前 4 行 */
    check_rows();
    int bad = 0;
    for (int row = 0; row < 4; row++) {
        for (int b = 0; b < g_B; b++) {
            float rf = ref_row(W + (size_t)row * (K / 4), S + (size_t)row * groups, b);
            float got = Y[(size_t)row * MAXB + b];
            float diff = fabsf(rf - got);
            float scale = fabsf(rf) + 1e-6f;
            if (diff / scale > 1e-3f) {
                printf("MISMATCH row %d b %d: got=%f ref=%f\n", row, b, got, rf); bad++;
            }
        }
    }
    printf("rows=%d K=%d B=%d threads=%d pin=%d weights=%.2f MB check=%s\n",
           ROWS, K, g_B, nthr, g_pin, wbytes / 1048576.0, bad ? "FAIL" : "OK");
    if (bad) return 2;

    /* 计时：常驻线程，预热 1s，量 3s */
    pthread_t th[16];
    arg_t args[16];
    g_stop = 0; g_bytes = 0;
    for (int i = 0; i < nthr; i++) {
        args[i].tid = i; args[i].nthr = nthr;
        pthread_create(&th[i], NULL, worker, &args[i]);
    }
    struct timespec ts = {1, 0};
    nanosleep(&ts, NULL);
    __atomic_store_n(&g_bytes, 0, __ATOMIC_RELAXED);
    double t0 = now_ms();
    ts.tv_sec = 3; ts.tv_nsec = 0;
    nanosleep(&ts, NULL);
    double t1 = now_ms();
    g_stop = 1;
    for (int i = 0; i < nthr; i++) pthread_join(th[i], NULL);

    double dt = (t1 - t0) / 1000.0;
    double bytes = (double)__atomic_load_n(&g_bytes, __ATOMIC_RELAXED);
    double bw = bytes / dt / 1e9;                       /* 权重字节/秒 */
    /* 一个 M 字节的模型、batch=B：tok/s = B * bw / M */
    printf("B=%d  %.2f GB/s  4B模型(949.5MB)→ %.2f tok/s (prefill)  2B(546.7MB)→ %.2f tok/s\n",
           g_B, bw,
           g_B * bw * 1e9 / (949.5 * 1048576.0),
           g_B * bw * 1e9 / (546.7 * 1048576.0));
    return 0;
}
