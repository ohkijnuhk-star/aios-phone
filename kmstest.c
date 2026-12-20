// kmstest.c — 不用 libdrm，直接 ioctl 走 DRM legacy KMS，在真屏上画东西
// 目标：验证「没有 Android 的 SurfaceFlinger，我们自己能接管屏幕」
//
// build: aarch64-linux-android29-clang -O2 -fPIE -pie kmstest.c -o kmstest
// run:   (先 stop surfaceflinger)  su -c /data/local/tmp/kmstest

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define DRM_IOCTL_BASE 'd'
#define DRM_IO(nr)        _IO(DRM_IOCTL_BASE, nr)
#define DRM_IOWR(nr, type) _IOWR(DRM_IOCTL_BASE, nr, type)

/* ---- DRM 结构体（与 linux drm_mode.h 对齐，4.9 内核） ---- */
struct drm_mode_modeinfo {
    u32 clock;
    u16 hdisplay, hsync_start, hsync_end, htotal, hskew;
    u16 vdisplay, vsync_start, vsync_end, vtotal, vscan;
    u32 vrefresh, flags, type;
    char name[32];
};

struct drm_mode_card_res {
    u64 fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
    u32 count_fbs, count_crtcs, count_connectors, count_encoders;
    u32 min_width, max_width, min_height, max_height;
};

struct drm_mode_get_connector {
    u64 encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
    u32 count_modes, count_props, count_encoders;
    u32 encoder_id, connector_id, connector_type, connector_type_id, connection;
    u32 mm_width, mm_height, subpixel, pad;
};

struct drm_mode_get_encoder {
    u32 encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones;
};

struct drm_mode_crtc {
    u64 set_connectors_ptr;
    u32 count_connectors;
    u32 crtc_id, fb_id, x, y, gamma_size, mode_valid;
    struct drm_mode_modeinfo mode;
};

struct drm_mode_fb_cmd {
    u32 fb_id, width, height, pitch, bpp, depth, handle;
};

struct drm_mode_create_dumb {
    u32 height, width, bpp, flags;
    u32 handle, pitch;
    u64 size;
};

struct drm_mode_map_dumb {
    u32 handle, pad;
    u64 offset;
};

#define DRM_IOCTL_MODE_GETRESOURCES     DRM_IOWR(0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_GETCRTC          DRM_IOWR(0xA1, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_SETCRTC          DRM_IOWR(0xA2, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_GETENCODER       DRM_IOWR(0xA6, struct drm_mode_get_encoder)
#define DRM_IOCTL_MODE_GETCONNECTOR     DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define DRM_IOCTL_MODE_ADDFRAMEBUFFER   DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_CREAT_DUMBBUFFER DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMBBUFFER   DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_MODE_DESTROY_DUMB     DRM_IOWR(0xB4, struct drm_mode_create_dumb)
#define DRM_IOCTL_SET_MASTER            DRM_IO(0x1e)
#define DRM_IOCTL_DROP_MASTER           DRM_IO(0x1f)

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
    int fd = open(path, O_RDWR);
    if (fd < 0) { printf("open %s 失败: %s\n", path, strerror(errno)); return 1; }

    u32 dummy = 0;
    if (ioctl(fd, DRM_IOCTL_SET_MASTER, &dummy) < 0)
        printf("[warn] SET_MASTER 失败: %s（可能 SurfaceFlinger 还占着 master）\n", strerror(errno));
    else
        printf("SET_MASTER 成功\n");

    /* ---- 1. 资源 ---- */
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof res);
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        printf("GETRESOURCES 失败: %s\n", strerror(errno)); return 2;
    }
    printf("resources: crtcs=%u connectors=%u encoders=%u fb=%u  (%ux%u .. %ux%u)\n",
           res.count_crtcs, res.count_connectors, res.count_encoders, res.count_fbs,
           res.min_width, res.min_height, res.max_width, res.max_height);

    u32 *crtcs = calloc(res.count_crtcs, 4);
    u32 *conns = calloc(res.count_connectors, 4);
    u32 *encs  = calloc(res.count_encoders, 4);
    u32 *fbs   = calloc(res.count_fbs ? res.count_fbs : 1, 4);
    res.crtc_id_ptr = (u64)(uintptr_t)crtcs;
    res.connector_id_ptr = (u64)(uintptr_t)conns;
    res.encoder_id_ptr = (u64)(uintptr_t)encs;
    res.fb_id_ptr = (u64)(uintptr_t)fbs;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        printf("GETRESOURCES(2) 失败: %s\n", strerror(errno)); return 2;
    }

    /* ---- 2. 找连上的 connector ---- */
    int chosen = -1;
    struct drm_mode_modeinfo mode;
    u32 conn_id = 0, enc_id = 0;
    for (u32 i = 0; i < res.count_connectors; i++) {
        struct drm_mode_get_connector c;
        memset(&c, 0, sizeof c);
        c.connector_id = conns[i];
        if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0) continue;
        printf("connector[%u] id=%u type=%u type_id=%u conn=%u modes=%u enc=%u\n",
               i, c.connector_id, c.connector_type, c.connector_type_id,
               c.connection, c.count_modes, c.encoder_id);
        if (c.connection != 1 || c.count_modes == 0) continue;   /* 1 = connected */
        u32 nmodes = c.count_modes;
        u32 nenc = c.count_encoders ? c.count_encoders : 1;
        struct drm_mode_modeinfo *modes = calloc(nmodes, sizeof(*modes));
        u32 *encs2 = calloc(nenc, 4);
        struct drm_mode_get_connector c2;
        memset(&c2, 0, sizeof c2);
        c2.connector_id = conns[i];
        c2.modes_ptr = (u64)(uintptr_t)modes;
        c2.count_modes = nmodes;          /* 内核按「容量」解释这个字段 */
        c2.encoders_ptr = (u64)(uintptr_t)encs2;
        c2.count_encoders = nenc;
        if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c2) < 0) { free(modes); free(encs2); continue; }
        if (c2.count_modes > 0) {
            mode = modes[0];
            conn_id = c2.connector_id;
            enc_id = c2.encoder_id;
            chosen = i;
            printf("  -> 选它: mode \"%s\" %ux%u @%uHz clk=%u  encoder_id=%u\n",
                   mode.name, mode.hdisplay, mode.vdisplay, mode.vrefresh, mode.clock, enc_id);
            for (u32 m = 0; m < c.count_modes && m < 6; m++)
                printf("     mode[%u] %s %ux%u@%u\n", m, modes[m].name, modes[m].hdisplay, modes[m].vdisplay, modes[m].vrefresh);
        }
        free(modes); free(encs2);
        if (chosen >= 0) break;
    }
    if (chosen < 0) { printf("没找到 connected 的 connector\n"); return 3; }

    /* ---- 3. encoder -> crtc ---- */
    u32 crtc_id = 0;
    if (enc_id) {
        struct drm_mode_get_encoder enc;
        memset(&enc, 0, sizeof enc);
        enc.encoder_id = enc_id;
        if (ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc) == 0) {
            crtc_id = enc.crtc_id;
            printf("encoder %u -> crtc %u (possible_crtcs=0x%x)\n", enc_id, crtc_id, enc.possible_crtcs);
        } else {
            printf("GETENCODER 失败: %s\n", strerror(errno));
        }
    }
    if (!crtc_id) {
        crtc_id = crtcs[0];
        printf("connector 没绑 encoder，直接用 crtc %u（共 %u 个）\n", crtc_id, res.count_crtcs);
    }

    /* ---- 4. dumb buffer ---- */
    u32 W = mode.hdisplay, H = mode.vdisplay;
    struct drm_mode_create_dumb cd;
    memset(&cd, 0, sizeof cd);
    cd.width = W; cd.height = H; cd.bpp = 32;
    if (ioctl(fd, DRM_IOCTL_MODE_CREAT_DUMBBUFFER, &cd) < 0) {
        printf("CREAT_DUMBBUFFER 失败: %s\n", strerror(errno)); return 5;
    }
    printf("dumb: handle=%u pitch=%u size=%llu\n", cd.handle, cd.pitch, (unsigned long long)cd.size);

    struct drm_mode_map_dumb md;
    memset(&md, 0, sizeof md);
    md.handle = cd.handle;
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMBBUFFER, &md) < 0) {
        printf("MAP_DUMB 失败: %s\n", strerror(errno)); return 6;
    }
    u32 *fb = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
    if (fb == MAP_FAILED) { printf("mmap 失败: %s\n", strerror(errno)); return 7; }

    /* ---- 5. 画一幅：蓝背景 + 白框 + 红绿块（XRGB8888） ---- */
    for (u32 y = 0; y < H; y++) {
        for (u32 x = 0; x < W; x++) {
            u32 px = 0x00102a5c;                       /* 深蓝 */
            if (x < 8 || y < 8 || x > W - 9 || y > H - 9) px = 0x00ffffff;   /* 白框 */
            if (x > W/2 - 80 && x < W/2 + 80 && y > H/2 - 80 && y < H/2 + 80) px = 0x00ff3030; /* 红块 */
            if (x > W/2 + 120 && x < W/2 + 280 && y > H/2 - 80 && y < H/2 + 80) px = 0x0030ff30; /* 绿块 */
            fb[y * (cd.pitch / 4) + x] = px;
        }
    }

    /* ---- 6. 上屏 ---- */
    struct drm_mode_fb_cmd fc;
    memset(&fc, 0, sizeof fc);
    fc.width = W; fc.height = H; fc.pitch = cd.pitch; fc.bpp = 32; fc.depth = 24; fc.handle = cd.handle;
    if (ioctl(fd, DRM_IOCTL_MODE_ADDFRAMEBUFFER, &fc) < 0) {
        printf("ADDFRAMEBUFFER 失败: %s\n", strerror(errno)); return 8;
    }
    printf("fb_id=%u\n", fc.fb_id);

    int ok = 0;
    for (u32 ci = 0; ci < res.count_crtcs && !ok; ci++) {
        u32 try_crtc = (ci == 0) ? crtc_id : crtcs[ci];
        struct drm_mode_crtc crtc;
        memset(&crtc, 0, sizeof crtc);
        crtc.crtc_id = try_crtc;
        crtc.fb_id = fc.fb_id;
        crtc.count_connectors = 1;
        crtc.set_connectors_ptr = (u64)(uintptr_t)&conn_id;
        crtc.mode_valid = 1;
        crtc.mode = mode;
        if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc) == 0) {
            ok = 1;
            crtc_id = try_crtc;
            printf("SETCRTC 成功 (crtc %u) —— 屏幕上应该出现了：蓝底+白框+红绿方块\n", try_crtc);
        } else {
            printf("SETCRTC(crtc %u) 失败: %s\n", try_crtc, strerror(errno));
        }
    }
    if (!ok) return 9;

    /* ---- 7. 验证 ---- */
    struct drm_mode_crtc chk;
    memset(&chk, 0, sizeof chk);
    chk.crtc_id = crtc_id;
    if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &chk) == 0)
        printf("GETCRTC: mode_valid=%u fb_id=%u mode=%ux%u\n",
               chk.mode_valid, chk.fb_id, chk.mode.hdisplay, chk.mode.vdisplay);

    printf("屏幕保持 20 秒方便确认...\n");
    sleep(300);
    ioctl(fd, DRM_IOCTL_DROP_MASTER, &dummy);
    return 0;
}

