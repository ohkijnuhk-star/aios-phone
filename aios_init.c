// aios_init.c — 极简「AI 系统」init：不依赖 Android / SurfaceFlinger / libdrm
//   mount devtmpfs/proc/sys → 打开 /dev/dri/card0 → KMS 设 1080x2340 → 自绘字体 → 读 evdev 触摸
//
// build: aarch64-linux-android29-clang -O2 -march=armv8.2-a -static -fPIE -pie aios_init.c -o aios_init
// 在 Android 上试跑：先 stop surfaceflinger + vendor.hwcomposer-2-3，再 su -c /data/local/tmp/aios_init
//   注意：试跑后要 reboot 才能恢复显示（start 服务不行）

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
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <linux/input.h>
#include <time.h>
#include <stdarg.h>
#include <dirent.h>
#include <sys/reboot.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;

#define DRM_IOCTL_BASE 'd'
#define DRM_IO(nr)         _IO(DRM_IOCTL_BASE, nr)
#define DRM_IOWR(nr, type) _IOWR(DRM_IOCTL_BASE, nr, type)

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
struct drm_mode_fb_cmd { u32 fb_id, width, height, pitch, bpp, depth, handle; };
struct drm_mode_create_dumb { u32 height, width, bpp, flags; u32 handle, pitch; u64 size; };
struct drm_mode_map_dumb { u32 handle, pad; u64 offset; };

#define DRM_IOCTL_MODE_GETRESOURCES     DRM_IOWR(0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_SETCRTC          DRM_IOWR(0xA2, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_GETENCODER       DRM_IOWR(0xA6, struct drm_mode_get_encoder)
#define DRM_IOCTL_MODE_GETCONNECTOR     DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define DRM_IOCTL_MODE_ADDFRAMEBUFFER   DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_CREAT_DUMBBUFFER DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMBBUFFER   DRM_IOWR(0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_SET_MASTER            DRM_IO(0x1e)
#define DRM_IOCTL_DROP_MASTER           DRM_IO(0x1f)

/* ---------------- 5x7 点阵字体 ---------------- */
static const char *CHARS = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:-,./";
/* 每个字形 7 行，每行 5 bit（高位在左） */
static const u8 FONT[][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* sp */
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
    {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, /* 2 */
    {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, /* 3 */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
    {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* D */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* G */
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
    {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* J */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* N */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* Q */
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
    {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* W */
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Z */
    {0x00,0x04,0x04,0x00,0x04,0x04,0x00}, /* : */
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, /* - */
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, /* , */
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, /* . */
    {0x01,0x02,0x02,0x04,0x08,0x08,0x10}, /* / */
};

/* ---------------- 帧缓冲绘图 ---------------- */
static u32 *FB; static u32 PITCH4; static u32 SW, SH;

static void px(u32 x, u32 y, u32 c) { if (x < SW && y < SH) FB[y * PITCH4 + x] = c; }

static void fill_rect(u32 x, u32 y, u32 w, u32 h, u32 c) {
    for (u32 j = 0; j < h; j++) for (u32 i = 0; i < w; i++) px(x + i, y + j, c);
}

static void draw_char(char ch, u32 x, u32 y, u32 scale, u32 c) {
    const char *p = strchr(CHARS, ch);
    if (!p) p = CHARS;
    const u8 *g = FONT[p - CHARS];
    for (int row = 0; row < 7; row++)
        for (int col = 0; col < 5; col++)
            if (g[row] & (1 << (4 - col)))
                fill_rect(x + col * scale, y + row * scale, scale, scale, c);
}

static void draw_text(const char *s, u32 x, u32 y, u32 scale, u32 c) {
    while (*s) { draw_char(*s, x, y, scale, c); x += 6 * scale; s++; }
}

/* 按名字找触摸屏（event 号重启会漂） */
static int open_touch(void) {
    char path[64], name[256];
    for (int i = 0; i < 12; i++) {
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        memset(name, 0, sizeof name);
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0 && strstr(name, "synaptics")) {
            printf("touch: %s (%s)\n", path, name);
            return fd;
        }
        close(fd);
    }
    printf("touch: not found\n");
    return -1;
}
/* ---------------- 诊断日志：stdout + /data/aios_diag.txt（挂 /data 写文件） ---------------- */
static int  diag_fd = -1;
static FILE *diag_fp = NULL;
static long diag_off = 0x100000;

static void try_mknod(const char *path, int major, int minor) {
    if (access(path, F_OK) == 0) return;
    if (mknod(path, S_IFBLK | 0600, makedev(major, minor)) < 0) { /* ignore */ }
}

static void diag_open(void) {
    /* 先试 /data (ext4 on sda17, major 8 minor 17) */
    mkdir("/data", 0777);
    try_mknod("/dev/sda17", 259, 1);
    try_mknod("/dev/block/sda17", 259, 1);
    int r = mount("/dev/sda17", "/data", "ext4", 0, NULL);
    if (r < 0) r = mount("/dev/block/sda17", "/data", "ext4", 0, NULL);
    if (r == 0) {
        diag_fp = fopen("/data/aios_diag.txt", "w");
    }
    if (!diag_fp) {
        /* 兜底：boot_b 原始分区 */
        diag_fd = open("/dev/sde39", O_WRONLY);
        if (diag_fd < 0) diag_fd = open("/dev/block/sde39", O_WRONLY);
    }
}

static void dlog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
    if (diag_fp) { fputs(buf, diag_fp); fflush(diag_fp); }
    else if (diag_fd >= 0) {
        ssize_t n = pwrite(diag_fd, buf, strlen(buf), diag_off);
        if (n > 0) diag_off += n;
    }
}
#define printf dlog
/* ---------------- KMS ---------------- */
static int   g_drm_fd = -1;
static u32   g_crtc_id, g_conn_id, g_fb_id;
static struct drm_mode_modeinfo g_mode;

static void kms_commit(void) {
    struct drm_mode_crtc crtc; memset(&crtc, 0, sizeof crtc);
    crtc.crtc_id = g_crtc_id; crtc.fb_id = g_fb_id;
    crtc.count_connectors = 1; crtc.set_connectors_ptr = (u64)(uintptr_t)&g_conn_id;
    crtc.mode_valid = 1; crtc.mode = g_mode;
    ioctl(g_drm_fd, DRM_IOCTL_MODE_SETCRTC, &crtc);
}
static int kms_setup(int *out_fd, u32 *out_w, u32 *out_h) {
    int fd = open("/dev/dri/card0", O_RDWR);
    if (fd < 0) { printf("open card0: %s\n", strerror(errno)); return -1; }
    if (ioctl(fd, DRM_IOCTL_SET_MASTER, 0) < 0) printf("[warn] SET_MASTER: %s\n", strerror(errno));

    struct drm_mode_card_res res; memset(&res, 0, sizeof res);
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) { perror("GETRESOURCES"); return -1; }
    u32 *crtcs = calloc(res.count_crtcs, 4);
    u32 *conns = calloc(res.count_connectors, 4);
    u32 *encs  = calloc(res.count_encoders, 4);
    res.crtc_id_ptr = (u64)(uintptr_t)crtcs;
    res.connector_id_ptr = (u64)(uintptr_t)conns;
    res.encoder_id_ptr = (u64)(uintptr_t)encs;
    ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res);

    struct drm_mode_modeinfo mode; u32 conn_id = 0; int found = 0;
    for (u32 i = 0; i < res.count_connectors && !found; i++) {
        struct drm_mode_get_connector c; memset(&c, 0, sizeof c);
        c.connector_id = conns[i];
        if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0) continue;
        if (c.connection != 1 || c.count_modes == 0) continue;
        u32 nm = c.count_modes;
        struct drm_mode_modeinfo *modes = calloc(nm, sizeof(*modes));
        struct drm_mode_get_connector c2; memset(&c2, 0, sizeof c2);
        c2.connector_id = conns[i];
        c2.modes_ptr = (u64)(uintptr_t)modes; c2.count_modes = nm;
        if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c2) < 0) { free(modes); continue; }
        if (c2.count_modes > 0) { mode = modes[0]; conn_id = c2.connector_id; found = 1; }
        free(modes);
    }
    if (!found) { printf("no connected connector\n"); return -1; }
    printf("connector %u mode %ux%u@%u\n", conn_id, mode.hdisplay, mode.vdisplay, mode.vrefresh);

    struct drm_mode_create_dumb cd; memset(&cd, 0, sizeof cd);
    cd.width = mode.hdisplay; cd.height = mode.vdisplay; cd.bpp = 32;
    if (ioctl(fd, DRM_IOCTL_MODE_CREAT_DUMBBUFFER, &cd) < 0) { perror("dumb"); return -1; }
    struct drm_mode_map_dumb md; memset(&md, 0, sizeof md); md.handle = cd.handle;
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMBBUFFER, &md) < 0) { perror("map_dumb"); return -1; }
    FB = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
    if (FB == MAP_FAILED) { perror("mmap"); return -1; }
    PITCH4 = cd.pitch / 4; SW = mode.hdisplay; SH = mode.vdisplay;

    struct drm_mode_fb_cmd fc; memset(&fc, 0, sizeof fc);
    fc.width = mode.hdisplay; fc.height = mode.vdisplay; fc.pitch = cd.pitch;
    fc.bpp = 32; fc.depth = 24; fc.handle = cd.handle;
    if (ioctl(fd, DRM_IOCTL_MODE_ADDFRAMEBUFFER, &fc) < 0) { perror("addfb"); return -1; }

    int ok = 0;
    for (u32 ci = 0; ci < res.count_crtcs && !ok; ci++) {
        struct drm_mode_crtc crtc; memset(&crtc, 0, sizeof crtc);
        crtc.crtc_id = crtcs[ci]; crtc.fb_id = fc.fb_id;
        crtc.count_connectors = 1; crtc.set_connectors_ptr = (u64)(uintptr_t)&conn_id;
        crtc.mode_valid = 1; crtc.mode = mode;
        if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc) == 0) { ok = 1; printf("SETCRTC ok (crtc %u)\n", crtcs[ci]); }
    }
    if (!ok) { printf("SETCRTC failed\n"); return -1; }
    g_drm_fd = fd; g_crtc_id = crtcs[0]; g_conn_id = conn_id; g_fb_id = fc.fb_id; g_mode = mode;
    *out_fd = fd; *out_w = mode.hdisplay; *out_h = mode.vdisplay;
    return 0;
}

static long now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---------------- 电源键（qpnp_pon）长按 >=1.5s → reboot ---------------- */
static int open_power(void) {
    char path[64], name[256];
    for (int i = 0; i < 16; i++) {
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        memset(name, 0, sizeof name);
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0 && strstr(name, "qpnp_pon")) {
            printf("power: %s (%s)\n", path, name);
            return fd;
        }
        close(fd);
    }
    printf("power: not found\n");
    return -1;
}

/* ---------------- USB gadget + adbd：让 PC 能在我们的系统里 adb shell ---------------- */
static int wrfile(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) { printf("wr %s: %s\n", path, strerror(errno)); return -1; }
    ssize_t n = write(fd, val, strlen(val));
    int e = errno;
    close(fd);
    if (n < 0) { printf("wr %s: %s\n", path, strerror(e)); return -1; }
    return 0;
}
static void mkd(const char *p) { if (mkdir(p, 0755) < 0 && errno != EEXIST) { /* ignore */ } }

/* 动态读 /sys/class/block/<name>/dev 拿 major:minor（259 下的次设备号每次启动都会变） */
static void mknod_blk_from_sysfs(const char *blkname, const char *devpath) {
    char p[160];
    snprintf(p, sizeof p, "/sys/class/block/%s/dev", blkname);
    FILE *f = fopen(p, "r");
    if (!f) { printf("no %s\n", p); return; }
    int maj = 0, min = 0;
    if (fscanf(f, "%d:%d", &maj, &min) != 2) { fclose(f); printf("parse %s fail\n", p); return; }
    fclose(f);
    unlink(devpath);
    if (mknod(devpath, S_IFBLK | 0600, makedev(maj, min)) < 0)
        printf("mknod %s (%d:%d): %s\n", devpath, maj, min, strerror(errno));
    else
        printf("mknod %s -> %d:%d\n", devpath, maj, min);
}
/* ---------------- 挂 runtime APEX（linker64 / libc 都在里面） ---------------- */
struct loop_info64_ {
    u64 lo_device, lo_inode, lo_rdevice, lo_offset, lo_sizelimit;
    u32 lo_number, lo_encrypt_type, lo_encrypt_key_size, lo_flags;
    u8  lo_file_name[64], lo_crypt_name[64], lo_encrypt_key[32];
    u64 lo_init[2];
};
#define LOOP_SET_FD       0x4C00
#define LOOP_SET_STATUS64 0x4C04
#define LOOP_CTL_GET_FREE 0x4C82

static void mount_runtime_apex(void) {
    mknod("/dev/loop-control", S_IFCHR | 0600, makedev(10, 237));
    for (int i = 0; i < 8; i++) {
        char p[64];
        snprintf(p, sizeof p, "/dev/loop%d", i);
        mknod(p, S_IFBLK | 0600, makedev(7, i));
    }
    int cfd = open("/dev/loop-control", O_RDWR);
    int n = -1;
    if (cfd >= 0) { n = ioctl(cfd, LOOP_CTL_GET_FREE); close(cfd); }
    if (n < 0) n = 0;
    char lp[64];
    snprintf(lp, sizeof lp, "/dev/loop%d", n);
    int lfd = open(lp, O_RDWR);
    if (lfd < 0) { printf("loop open %s: %s\n", lp, strerror(errno)); return; }

    const char *ap = "/system/apex/com.android.runtime.release.apex";
    int afd = open(ap, O_RDONLY);
    if (afd < 0) { printf("apex open: %s\n", strerror(errno)); return; }
    errno = 0;
    if (ioctl(lfd, LOOP_SET_FD, afd) < 0) { printf("LOOP_SET_FD: %s\n", strerror(errno)); }
    struct loop_info64_ info;
    memset(&info, 0, sizeof info);
    info.lo_offset = 8192;
    info.lo_sizelimit = 101412864;
    errno = 0;
    if (ioctl(lfd, LOOP_SET_STATUS64, &info) < 0) printf("LOOP_SET_STATUS64: %s\n", strerror(errno));

    mkd("/apex");
    mkd("/apex/com.android.runtime");
    errno = 0;
    if (mount(lp, "/apex/com.android.runtime", "ext4", MS_RDONLY, NULL) < 0)
        printf("mount apex: %s\n", strerror(errno));
    else
        printf("apex mounted via %s\n", lp);
    printf("linker64 present=%d\n", access("/apex/com.android.runtime/bin/linker64", F_OK) == 0);
}
static char g_udc[64] = "";

static void setup_adb(void) {
    mknod("/dev/null", S_IFCHR | 0666, makedev(1, 3));
    mknod("/dev/zero", S_IFCHR | 0666, makedev(1, 5));
    mknod("/dev/urandom", S_IFCHR | 0666, makedev(1, 9));
    mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));

    mkd("/config");
    errno = 0;
    if (mount("configfs", "/config", "configfs", 0, NULL) < 0)
        printf("mount configfs: %s\n", strerror(errno));

    const char *g = "/config/usb_gadget/g1";
    char p[256];
    mkd("/config/usb_gadget");
    mkd(g);
    snprintf(p, sizeof p, "%s/idVendor", g);    wrfile(p, "0x2a70");
    snprintf(p, sizeof p, "%s/idProduct", g);   wrfile(p, "0x4ee7");
    snprintf(p, sizeof p, "%s/bcdUSB", g);      wrfile(p, "0x0210");
    snprintf(p, sizeof p, "%s/bcdDevice", g);   wrfile(p, "0x0409");

    snprintf(p, sizeof p, "%s/strings", g);                mkd(p);
    snprintf(p, sizeof p, "%s/strings/0x409", g);          mkd(p);
    snprintf(p, sizeof p, "%s/strings/0x409/serialnumber", g); wrfile(p, "7b882560");
    snprintf(p, sizeof p, "%s/strings/0x409/manufacturer", g); wrfile(p, "OnePlus");
    snprintf(p, sizeof p, "%s/strings/0x409/product", g);      wrfile(p, "OnePlus");

    snprintf(p, sizeof p, "%s/functions", g);      mkd(p);
    snprintf(p, sizeof p, "%s/functions/ffs.adb", g); mkd(p);

    snprintf(p, sizeof p, "%s/configs", g);        mkd(p);
    snprintf(p, sizeof p, "%s/configs/b.1", g);    mkd(p);
    snprintf(p, sizeof p, "%s/configs/b.1/strings", g);       mkd(p);
    snprintf(p, sizeof p, "%s/configs/b.1/strings/0x409", g); mkd(p);
    snprintf(p, sizeof p, "%s/configs/b.1/strings/0x409/configuration", g); wrfile(p, "adb");
    snprintf(p, sizeof p, "%s/configs/b.1/MaxPower", g);      wrfile(p, "500");
    snprintf(p, sizeof p, "%s/configs/b.1/bmAttributes", g);  wrfile(p, "0x80");

    /* f1 -> functions/ffs.adb 符号链接 */
    char ln[256], tgt[256];
    snprintf(ln, sizeof ln, "%s/configs/b.1/f1", g);
    snprintf(tgt, sizeof tgt, "%s/functions/ffs.adb", g);
    if (symlink(tgt, ln) < 0 && errno != EEXIST) printf("symlink f1: %s\n", strerror(errno));

    /* functionfs */
    mkd("/dev/usb-ffs"); mkd("/dev/usb-ffs/adb");
    errno = 0;
    if (mount("adb", "/dev/usb-ffs/adb", "functionfs", 0, NULL) < 0)
        printf("mount functionfs: %s\n", strerror(errno));

    /* 挂 system：sda13 是 system-as-root 布局（根下有 system/），
       先挂到 /sysimg，再把 /sysimg/system bind 到 /system */
    mknod_blk_from_sysfs("sda13", "/dev/sda13");
    mknod_blk_from_sysfs("sda17", "/dev/sda17");   /* 259:? 动态，必须查 sysfs */
    mkd("/sysimg"); mkd("/system"); mkd("/data");
    errno = 0;
    int rs = mount("/dev/sda13", "/sysimg", "ext4", MS_RDONLY, NULL);
    printf("mount /sysimg rc=%d errno=%d\n", rs, errno);
    if (rs == 0) {
        errno = 0;
        int rb = mount("/sysimg/system", "/system", NULL, MS_BIND, NULL);
        printf("bind /system rc=%d errno=%d\n", rb, errno);
        if (rb == 0) mount_runtime_apex();
    }
    errno = 0;
    int rd = mount("/dev/sda17", "/data", "ext4", 0, NULL);
    printf("mount /data rc=%d errno=%d\n", rd, errno);

    /* 最后绑 UDC：dwc3 是异步 probe，要等 /sys/class/udc 有名字 */
    char udc[64] = "";
    int uw = 0;
    while (uw < 20000) {
        DIR *d = opendir("/sys/class/udc");
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (e->d_name[0] != '.') { snprintf(udc, sizeof udc, "%s", e->d_name); break; }
            }
            closedir(d);
            if (udc[0]) break;
        }
        usleep(200000);
        uw += 200;
    }
    printf("udc='%s' (waited %d ms)\n", udc, uw);
    snprintf(g_udc, sizeof g_udc, "%s", udc);
    printf("gadget ready (UDC 绑定推迟到 adbd 打开 ffs 之后)\n");
}

/* adbd 打开 functionfs 并写描述符后，才能绑 UDC；否则 composite bind 返回 ENODEV */
static void bind_udc(void) {
    if (!g_udc[0]) { printf("bind_udc: no udc\n"); return; }
    int w = 0;
    while (w < 8000 && access("/dev/usb-ffs/adb/ep1", F_OK) != 0) {
        usleep(200000);
        w += 200;
    }
    printf("ffs ep1 present=%d (waited %dms)\n", access("/dev/usb-ffs/adb/ep1", F_OK) == 0, w);
    char p[256];
    snprintf(p, sizeof p, "/config/usb_gadget/g1/UDC");
    wrfile(p, g_udc);
    printf("UDC bound with '%s'\n", g_udc);
}

static void start_adbd(void) {
    if (access("/system/bin/adbd", F_OK) != 0) { printf("no /system/bin/adbd\n"); return; }
    pid_t pid = fork();
    if (pid == 0) {
        /* 把 adbd 的 stdout/stderr 也导到 boot_b（偏移 2MB），方便回来读错误 */
        int lfd = open("/dev/sde39", O_WRONLY);
        if (lfd >= 0) {
            lseek(lfd, 0x200000, SEEK_SET);
            dup2(lfd, 1);
            dup2(lfd, 2);
            if (lfd > 2) close(lfd);
        }
        setenv("LD_PRELOAD", "/libpropstub.so", 1);
        setenv("LD_LIBRARY_PATH", "/system/lib64:/system/lib", 1);
        setenv("PATH", "/system/bin:/system/xbin", 1);
        setenv("ANDROID_ROOT", "/system", 1);
        setenv("ANDROID_DATA", "/data", 1);
        execl("/system/bin/adbd", "adbd", (char *)NULL);
        const char *m = "execl /system/bin/adbd FAILED\n";
        write(2, m, strlen(m));
        _exit(127);
    }
    printf("adbd forked pid=%d\n", (int)pid);
}
/* ---------------- 跑 llama.cpp 拿一句回答（stdout = 生成文本） ---------------- */
static int run_llm_sys(char *out, size_t outsz, const char *sys, const char *prompt) {
    int fds[2];
    if (pipe(fds) < 0) return -1;
    pid_t p = fork();
    if (p == 0) {
        dup2(fds[1], 1);
        close(fds[0]); close(fds[1]);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); if (dn > 2) close(dn); }
        setenv("LD_LIBRARY_PATH", "/data/aios/llama:/system/lib64:/apex/com.android.runtime/lib64/bionic", 1);
        chdir("/data/aios/llama");
        if (sys && sys[0]) {
            execl("/data/aios/llama/llama-completion", "/data/aios/llama/llama-completion",
                  "-m", "/data/aios/bonsai-2b-q2_0.gguf", "-sys", sys,
                  "-p", prompt, "-n", "128", "-t", "6", "-c", "512", "-rea", "off", (char *)NULL);
        } else {
            execl("/data/aios/llama/llama-completion", "/data/aios/llama/llama-completion",
                  "-m", "/data/aios/bonsai-2b-q2_0.gguf",
                  "-p", prompt, "-n", "128", "-t", "6", "-c", "512", "-rea", "off", (char *)NULL);
        }
        char em[64];
        int el = snprintf(em, sizeof em, "EXECFAIL %d %s", errno, strerror(errno));
        write(1, em, el);
        _exit(127);
    }
    close(fds[1]);
    size_t n = 0; ssize_t r;
    while (n + 1 < outsz && (r = read(fds[0], out + n, outsz - 1 - n)) > 0) n += (size_t)r;
    out[n] = 0;
    close(fds[0]);
    int st = 0;
    waitpid(p, &st, 0);
    printf("run_llm: child status=%d bytes=%d\n", st, (int)n);
    return (int)n;
}
static int run_llm(char *out, size_t outsz, const char *prompt) { return run_llm_sys(out, outsz, NULL, prompt); }

/* ---------------- 硬件工具（给模型调用） ---------------- */
static int sysfs_wr(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    int r = (int)write(fd, val, strlen(val));
    close(fd);
    return r < 0 ? -1 : 0;
}
static int sysfs_rd(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) { buf[0] = 0; return -1; }
    int r = (int)read(fd, buf, n - 1);
    close(fd);
    if (r < 0) r = 0;
    buf[r] = 0;
    while (r > 0 && (buf[r-1] == '\n' || buf[r-1] == '\r' || buf[r-1] == ' ')) buf[--r] = 0;
    return r;
}

static int tool_exec(const char *name, const char *args, char *out, size_t outsz) {
    if (!strcmp(name, "torch")) {
        int v = atoi(args); if (v < 0) v = 0; if (v > 500) v = 500;
        char b[16]; snprintf(b, sizeof b, "%d", v);
        int r = sysfs_wr("/sys/class/leds/led:torch_0/brightness", b);
        snprintf(out, outsz, "TORCH %d %s", v, r == 0 ? "OK" : "FAIL");
        return r;
    }
    if (!strcmp(name, "vibrate")) {
        int v = atoi(args); if (v <= 0) v = 200; if (v > 5000) v = 5000;
        char b[16]; snprintf(b, sizeof b, "%d", v);
        sysfs_wr("/sys/class/leds/vibrator/duration", b);
        int r = sysfs_wr("/sys/class/leds/vibrator/activate", "1");
        snprintf(out, outsz, "VIBRATE %dMS %s", v, r == 0 ? "OK" : "FAIL");
        return r;
    }
    if (!strcmp(name, "bright")) {
        int v = atoi(args); if (v < 0) v = 0; if (v > 1023) v = 1023;
        char b[16]; snprintf(b, sizeof b, "%d", v);
        int r = sysfs_wr("/sys/class/backlight/panel0-backlight/brightness", b);
        snprintf(out, outsz, "BRIGHT %d %s", v, r == 0 ? "OK" : "FAIL");
        return r;
    }
    if (!strcmp(name, "battery")) {
        char c[32], st[32];
        sysfs_rd("/sys/class/power_supply/battery/capacity", c, sizeof c);
        sysfs_rd("/sys/class/power_supply/battery/status", st, sizeof st);
        snprintf(out, outsz, "BATTERY %s%% %s", c, st);
        return 0;
    }
    if (!strcmp(name, "temp")) {
        char t[32];
        sysfs_rd("/sys/class/thermal/thermal_zone0/temp", t, sizeof t);
        snprintf(out, outsz, "TEMP %dC", atoi(t) / 1000);
        return 0;
    }
    if (!strcmp(name, "cpu")) {
        char f[32];
        sysfs_rd("/sys/devices/system/cpu/cpu4/cpufreq/scaling_cur_freq", f, sizeof f);
        snprintf(out, outsz, "CPU BIG %d MHz", atoi(f) / 1000);
        return 0;
    }
    if (!strcmp(name, "time")) {
        time_t now = time(NULL);
        struct tm tmv; localtime_r(&now, &tmv);
        snprintf(out, outsz, "TIME %02d:%02d", tmv.tm_hour, tmv.tm_min);
        return 0;
    }
    if (!strcmp(name, "led")) {
        int r = 0, g = 0, b = 0;
        sscanf(args, "%d %d %d", &r, &g, &b);
        char v[16];
        snprintf(v, sizeof v, "%d", r); sysfs_wr("/sys/class/leds/red/brightness", v);
        snprintf(v, sizeof v, "%d", g); sysfs_wr("/sys/class/leds/green/brightness", v);
        snprintf(v, sizeof v, "%d", b); sysfs_wr("/sys/class/leds/blue/brightness", v);
        snprintf(out, outsz, "LED %d %d %d OK", r, g, b);
        return 0;
    }
    snprintf(out, outsz, "UNKNOWN TOOL %s", name);
    return -1;
}

static void lower_ascii(const char *in, char *out, size_t n) {
    size_t i = 0;
    for (; in[i] && i + 1 < n; i++) {
        char c = in[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[i] = c;
    }
    out[i] = 0;
}

/* 确定性意图路由：小模型不可靠，硬件动作我们直接做 */
static int intent_route(const char *t, char *tool, size_t tl, char *args, size_t al) {
    tool[0] = 0; args[0] = 0;
    int off = (strstr(t, "\xe5\x85\xb3") != NULL) || (strstr(t, "off") != NULL) || (strstr(t, "close") != NULL);
    if (strstr(t, "\xe6\x89\x8b\xe7\x94\xb5") || strstr(t, "torch") || strstr(t, "flashlight") ||
        strstr(t, "\xe5\xbc\x80\xe7\x81\xaf") || strstr(t, "\xe5\x85\xb3\xe7\x81\xaf")) {
        snprintf(tool, tl, "torch");
        snprintf(args, al, "%d", off ? 0 : 500);
        return 1;
    }
    if (strstr(t, "\xe6\x8c\xaf\xe5\x8a\xa8") || strstr(t, "\xe9\x9c\x87") || strstr(t, "vibrat")) {
        snprintf(tool, tl, "vibrate"); snprintf(args, al, "400"); return 1;
    }
    if (strstr(t, "\xe4\xba\xae\xe5\xba\xa6") || strstr(t, "bright") || strstr(t, "\xe4\xba\xae")) {
        snprintf(tool, tl, "bright");
        snprintf(args, al, "%d", off ? 80 : 1023);
        return 1;
    }
    if (strstr(t, "\xe7\x94\xb5\xe9\x87\x8f") || strstr(t, "\xe7\x94\xb5\xe6\xb1\xa0") || strstr(t, "battery")) {
        snprintf(tool, tl, "battery"); return 1;
    }
    if (strstr(t, "\xe6\xb8\xa9\xe5\xba\xa6") || strstr(t, "\xe7\x83\xad") || strstr(t, "temp")) {
        snprintf(tool, tl, "temp"); return 1;
    }
    if (strstr(t, "cpu") || strstr(t, "\xe9\xa2\x91\xe7\x8e\x87")) { snprintf(tool, tl, "cpu"); return 1; }
    if (strstr(t, "\xe6\x97\xb6\xe9\x97\xb4") || strstr(t, "\xe5\x87\xa0\xe7\x82\xb9") || strstr(t, "time")) {
        snprintf(tool, tl, "time"); return 1;
    }
    if (strstr(t, "led") || strstr(t, "\xe9\x80\x9a\xe7\x9f\xa5\xe7\x81\xaf")) {
        snprintf(tool, tl, "led"); snprintf(args, al, "0 100 0"); return 1;
    }
    return 0;
}
/* 大写 + 折行，画到屏幕上 */
static void draw_block(char *s, int x, int y, int scale, int maxcols, u32 col) {
    for (char *p = s; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    int len = (int)strlen(s), i = 0, line = 0;
    while (i < len && line < 14) {
        char tmp[64];
        int k = 0;
        while (i < len && k < maxcols) {
            char c = s[i++];
            if (c == '\n') break;
            if (c < 32) c = ' ';
            tmp[k++] = c;
        }
        tmp[k] = 0;
        draw_text(tmp, x, y + line * (scale * 9) + line * 2, scale, col);
        line++;
    }
}
/* ---------------- 对话 UI：触摸键盘 + 中文 ---------------- */
static const char *ROW0 = "QWERTYUIOP";
static const char *ROW1 = "ASDFGHJKL";
static const char *ROW2 = "ZXCVBNM";
static u32 UI_W, UI_H;
static char g_input[128];
static int  g_inlen = 0;
static char g_reply[1400];
#define KB_Y0 1020
#define KBL_H 250
#define KEY_STEP 258
#define KBL_W 108

/* ---- 中文数据 ---- */
static unsigned char *g_hzk = NULL;
static unsigned char *g_zh  = NULL;
static u32 g_nuni = 0, g_npy = 0, g_unioff = 0, g_pyoff = 0;

static unsigned char *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)(sz > 0 ? sz : 1));
    if (b) fread(b, 1, (size_t)sz, f);
    fclose(f);
    if (len) *len = (size_t)sz;
    return b;
}

static void zh_load(void) {
    size_t n = 0;
    g_hzk = slurp("/data/aios/hzk16s", &n);
    printf("hzk16 %s %zu\n", g_hzk ? "ok" : "MISS", n);
    size_t zn = 0;
    g_zh = slurp("/data/aios/zh.bin", &zn);
    if (g_zh && zn > 20 && memcmp(g_zh, "ZHBF", 4) == 0) {
        g_nuni   = (u32)g_zh[4]  | ((u32)g_zh[5]  << 8) | ((u32)g_zh[6]  << 16) | ((u32)g_zh[7]  << 24);
        g_npy    = (u32)g_zh[8]  | ((u32)g_zh[9]  << 8) | ((u32)g_zh[10] << 16) | ((u32)g_zh[11] << 24);
        g_unioff = (u32)g_zh[12] | ((u32)g_zh[13] << 8) | ((u32)g_zh[14] << 16) | ((u32)g_zh[15] << 24);
        g_pyoff  = (u32)g_zh[16] | ((u32)g_zh[17] << 8) | ((u32)g_zh[18] << 16) | ((u32)g_zh[19] << 24);
        printf("zh.bin uni=%u py=%u\n", g_nuni, g_npy);
    } else { g_zh = NULL; printf("zh.bin MISS\n"); }
}

static int zh_cell_of(u32 cp) {
    if (!g_zh) return -1;
    const u32 *t = (const u32 *)(g_zh + g_unioff);
    int lo = 0, hi = (int)g_nuni - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        u32 v = t[mid];
        u32 u = v & 0xFFFF;
        if (u == cp) return (int)(v >> 16);
        if (u < cp) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}

static void draw_glyph16(int cell, int x, int y, int scale, u32 col) {
    const unsigned char *g = g_hzk + (size_t)cell * 32;
    for (int r = 0; r < 16; r++) {
        unsigned int bits = ((unsigned int)g[r * 2] << 8) | g[r * 2 + 1];
        if (!bits) continue;
        for (int c = 0; c < 16; c++)
            if (bits & (0x8000u >> c)) fill_rect(x + c * scale, y + r * scale, scale, scale, col);
    }
}

static int utf8_decode(const unsigned char *s, u32 *cp) {
    unsigned char c = s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0) { *cp = (u32)((c & 0x1F) << 6) | (u32)(s[1] & 0x3F); return 2; }
    if ((c & 0xF0) == 0xE0) { *cp = (u32)((c & 0x0F) << 12) | (u32)((s[1] & 0x3F) << 6) | (u32)(s[2] & 0x3F); return 3; }
    *cp = '?'; return 1;
}

static int zh_w(u32 cp, int scale) {
    if (cp < 0x80) return 6 * scale;
    return zh_cell_of(cp) >= 0 ? 16 * scale + 2 : 8 * scale;
}

static int draw_mixed(const char *s, int x, int y, int scale, u32 col) {
    int cx = x;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        u32 cp; int n = utf8_decode(p, &cp);
        if (cp < 0x80) { char t[2] = { (char)cp, 0 }; draw_text(t, cx, y, scale, col); }
        else { int c = zh_cell_of(cp); if (c >= 0 && g_hzk) draw_glyph16(c, cx, y, scale, col); }
        cx += zh_w(cp, scale);
        p += n;
    }
    return cx - x;
}

static void draw_block_zh(const char *s, int x, int y, int scale, int maxpx, u32 col) {
    int cx = x, cy = y, line = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p && line < 20) {
        u32 cp; int n = utf8_decode(p, &cp);
        if (cp == '\n') { cx = x; cy += 18 * scale; line++; p += n; continue; }
        int w = zh_w(cp, scale);
        if (cx + w > x + maxpx) { cx = x; cy += 18 * scale; line++; continue; }
        if (cp < 0x80) {
            char t[2] = { (char)cp, 0 };
            if (cp >= 'a' && cp <= 'z') t[0] = (char)(cp - 32);
            draw_text(t, cx, cy, scale, col);
        } else {
            int c = zh_cell_of(cp);
            if (c >= 0 && g_hzk) draw_glyph16(c, cx, cy, scale, col);
        }
        cx += w;
        p += n;
    }
}

/* ---- 拼音输入 ---- */
static int g_pymode = 0;
static char g_py[32];
static int  g_pylen = 0;
static u16  g_cand[24];
static int  g_ncand = 0;

static int py_lookup(const char *syl, u16 *out, int max) {
    if (!g_zh || !syl[0]) return 0;
    const unsigned char *p = g_zh + g_pyoff;
    int sl = (int)strlen(syl);
    for (u32 i = 0; i < g_npy; i++) {
        int l = p[0];
        int nc = p[1 + l];
        if (l == sl && memcmp(p + 1, syl, (size_t)sl) == 0) {
            if (nc > max) nc = max;
            for (int k = 0; k < nc; k++) out[k] = (u16)(p[2 + l + k * 2] | (p[3 + l + k * 2] << 8));
            return nc;
        }
        p += 2 + l + nc * 2;
    }
    return 0;
}

static void py_refresh(void) {
    g_ncand = (g_pymode && g_pylen > 0) ? py_lookup(g_py, g_cand, 24) : 0;
}

static void ui_add_uni(u32 cp) {
    char t[4]; int n;
    if (cp < 0x80) { t[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { t[0] = (char)(0xC0 | (cp >> 6)); t[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else { t[0] = (char)(0xE0 | (cp >> 12)); t[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); t[2] = (char)(0x80 | (cp & 0x3F)); n = 3; }
    if (g_inlen + n < (int)sizeof(g_input) - 1) { memcpy(g_input + g_inlen, t, (size_t)n); g_inlen += n; g_input[g_inlen] = 0; }
}

static void ui_del(void) {
    if (g_inlen <= 0) return;
    int k = g_inlen - 1;
    while (k > 0 && ((unsigned char)g_input[k] & 0xC0) == 0x80) k--;
    g_inlen = k; g_input[g_inlen] = 0;
}

static void draw_key(int x, int y, int w, int h, const char *label, u32 bg, u32 fg) {
    fill_rect(x + 3, y + 3, w - 6, h - 6, bg);
    int n = (int)strlen(label);
    int sc = (n <= 2) ? 6 : 4;
    int tw = n * 6 * sc - sc;
    int cx = x + (w - tw) / 2;
    int cy = y + (h - 7 * sc) / 2;
    draw_text(label, cx, cy, sc, fg);
}

static void draw_ui(void) {
    fill_rect(0, 0, UI_W, UI_H, 0x00101420);
    draw_text("AI OS", 60, 24, 8, 0x00ffffff);
    draw_text("NO ANDROID", 660, 40, 4, 0x0040e0ff);
    /* 对话区 */
    if (g_reply[0]) draw_block_zh(g_reply, 60, 120, 2, 960, 0x00ffffff);
    else draw_text("TAP A KEY BELOW", 60, 120, 5, 0x00808080);
    /* 输入行 */
    draw_text(">", 24, 872, 5, 0x0080ff80);
    draw_mixed(g_input, 70, 866, 2, 0x00ffff00);
    /* 拼音行 + 候选栏 */
    if (g_pymode) {
        draw_text(g_py, 40, 942, 5, 0x00ffa040);
        for (int i = 0; i < g_ncand && i < 24; i++) {
            int cx = 40 + i * 40;
            int c = zh_cell_of(g_cand[i]);
            if (c >= 0 && g_hzk) draw_glyph16(c, cx, 986, 2, 0x00ffe080);
        }
    }
    /* 键盘 */
    for (int i = 0; i < 10; i++) { char t[2] = { ROW0[i], 0 }; draw_key(i * KBL_W, KB_Y0, KBL_W, KBL_H, t, 0x0030303a, 0x00ffffff); }
    for (int i = 0; i < 9; i++)  { char t[2] = { ROW1[i], 0 }; draw_key(i * KBL_W, KB_Y0 + KEY_STEP, KBL_W, KBL_H, t, 0x0030303a, 0x00ffffff); }
    draw_key(9 * KBL_W, KB_Y0 + KEY_STEP, KBL_W, KBL_H, "<-", 0x00503030, 0x00ffffff);
    for (int i = 0; i < 7; i++)  { char t[2] = { ROW2[i], 0 }; draw_key(i * KBL_W, KB_Y0 + 2 * KEY_STEP, KBL_W, KBL_H, t, 0x0030303a, 0x00ffffff); }
    draw_key(7 * KBL_W, KB_Y0 + 2 * KEY_STEP, KBL_W, KBL_H, ".", 0x0030303a, 0x00ffffff);
    draw_key(8 * KBL_W, KB_Y0 + 2 * KEY_STEP, KBL_W, KBL_H, ",", 0x0030303a, 0x00ffffff);
    draw_key(9 * KBL_W, KB_Y0 + 2 * KEY_STEP, KBL_W, KBL_H, "SEND", 0x00206040, 0x00ffffff);
    draw_key(0, KB_Y0 + 3 * KEY_STEP, 756, KBL_H, "SPACE", 0x0030303a, 0x00ffffff);
    draw_key(756, KB_Y0 + 3 * KEY_STEP, 324, KBL_H, g_pymode ? "ZH" : "EN", g_pymode ? 0x00406020 : 0x00203060, 0x00ffffff);
    kms_commit();
}

static void ui_parse_reply(char *raw) {
    char *p = strstr(raw, "</think>");
    if (p) p += 8; else p = raw;
    while (*p == '\n' || *p == '\r' || *p == ' ') p++;
    char *e = strstr(p, "> EOF");
    if (e) *e = 0;
    int n = (int)strlen(p);
    while (n > 0 && (p[n-1] == '\n' || p[n-1] == '\r' || p[n-1] == ' ')) p[--n] = 0;
    snprintf(g_reply, sizeof g_reply, "%s", p);
}

#define AIOS_SYS \
"You ARE the real AI operating system running natively on this OnePlus 6T phone hardware (no Android, no emulator, no simulator). " \
"You are NOT a simulator and NOT a demo. Do not ever claim to be a simulator or emulator.\n" \
"You control the real phone hardware: torch, vibrate, brightness, battery, temperature, cpu, time, led.\n" \
"To use a tool, output exactly one line like: <call>name args</call>\n" \
"Tools:\n" \
"torch N = flashlight brightness 0..500 (0 off)\n" \
"vibrate MS = vibrate for MS milliseconds\n" \
"bright N = screen brightness 0..1023\n" \
"battery = read battery level\n" \
"temp = read phone temperature\n" \
"cpu = read cpu frequency\n" \
"time = read current time\n" \
"led R G B = notification led\n" \
"After you call a tool you get a line [TOOL RESULT: ...]; then answer the user briefly in Chinese."

static const char *CAP_TEXT =
  "\xe6\x88\x91\xe8\x83\xbd\xe5\x81\x9a\xe4\xbb\x80\xe4\xb9\x88\xef\xbc\x9a\n"
  "1 \xe6\x89\x8b\xe7\x94\xb5\xe7\xad\x92  -  \xe8\xaf\xb4 torch \xe6\x88\x96 \xe6\x89\x8b\xe7\x94\xb5\xe7\xad\x92\n"
  "2 \xe6\x8c\xaf\xe5\x8a\xa8    -  \xe8\xaf\xb4 \xe6\x8c\xaf\xe5\x8a\xa8\n"
  "3 \xe8\x83\x8c\xe5\x85\x89    -  \xe8\xaf\xb4 \xe4\xba\xae\xe5\xba\xa6\n"
  "4 \xe7\x94\xb5\xe9\x87\x8f    -  \xe8\xaf\xb4 \xe7\x94\xb5\xe9\x87\x8f\n"
  "5 \xe6\xb8\xa9\xe5\xba\xa6    -  \xe8\xaf\xb4 \xe6\xb8\xa9\xe5\xba\xa6\n"
  "6 CPU \xe4\xb8\xbb\xe9\xa2\x91 -  \xe8\xaf\xb4 \xe9\xa2\x91\xe7\x8e\x87\n"
  "7 \xe6\x8a\xa5\xe6\x97\xb6    -  \xe8\xaf\xb4 \xe6\x97\xb6\xe9\x97\xb4\n"
  "8 \xe9\x80\x9a\xe7\x9f\xa5\xe7\x81\xaf  -  \xe8\xaf\xb4 led\n"
  "\xe6\x88\x91\xe7\x9b\xb4\xe6\x8e\xa5\xe8\xb7\x91\xe5\x9c\xa8\xe4\xb8\x80\xe5\x8a\xa0" "6T\xe7\xa1\xac\xe4\xbb\xb6\xe4\xb8\x8a\xef\xbc\x8c\xe6\xb2\xa1\xe6\x9c\x89Android\xef\xbc\x8c\xe4\xb8\x8d\xe6\x98\xaf\xe6\xa8\xa1\xe6\x8b\x9f\xe5\x99\xa8\xe3\x80\x82";
static void ui_send(void) {
    if (g_inlen == 0) return;
    snprintf(g_reply, sizeof g_reply, "THINKING...");
    draw_ui();
    char raw[2048];
    char ctx[768];
    char tool[32], args[32], tres[128], low[256];
    lower_ascii(g_input, low, sizeof low);
    int n = 0, rounds = 0;
    /* 能力类问题：确定性回答，不让小模型瞎编 */
    if (strstr(low, "\xe8\x83\xbd\xe5\x81\x9a\xe4\xbb\x80\xe4\xb9\x88") ||
        strstr(low, "\xe4\xbc\x9a\xe4\xbb\x80\xe4\xb9\x88") ||
        strstr(low, "\xe6\x98\xaf\xe8\xb0\x81") ||
        strstr(low, "what can you") || strstr(low, "who are you")) {
        snprintf(g_reply, sizeof g_reply, "%s", CAP_TEXT);
        printf("capability answer\n");
        g_inlen = 0; g_input[0] = 0;
        draw_ui();
        return;
    }
    if (intent_route(low, tool, sizeof tool, args, sizeof args)) {
        tool_exec(tool, args, tres, sizeof tres);
        printf("intent -> %s %s => %s\n", tool, args, tres);
        snprintf(ctx, sizeof ctx, "%s\n[TOOL RESULT: %s]", g_input, tres);
        n = run_llm_sys(raw, sizeof raw, AIOS_SYS, ctx);
    } else {
        snprintf(ctx, sizeof ctx, "%s", g_input);
        n = run_llm_sys(raw, sizeof raw, AIOS_SYS, ctx);
    }
    while (n > 0 && rounds < 3) {
        ui_parse_reply(raw);
        char *t = strstr(g_reply, "<call>");
        char *te = t ? strstr(t, "</call>") : NULL;
        if (!t || !te) break;
        char call[128];
        size_t cl = (size_t)(te - t - 6);
        if (cl > sizeof call - 1) cl = sizeof call - 1;
        memcpy(call, t + 6, cl); call[cl] = 0;
        char *sp = strchr(call, ' ');
        const char *name = call, *args = "";
        if (sp) { *sp = 0; args = sp + 1; }
        char tres[128];
        int ok = tool_exec(name, args, tres, sizeof tres);
        printf("tool %s(%s) ok=%d -> %s\n", name, args, ok, tres);
        snprintf(ctx, sizeof ctx, "%s\n[TOOL RESULT: %s]", g_input, tres);
        n = run_llm_sys(raw, sizeof raw, AIOS_SYS, ctx);
        rounds++;
    }
    if (n > 0) ui_parse_reply(raw); else snprintf(g_reply, sizeof g_reply, "MODEL ERROR");
    char *t2 = strstr(g_reply, "<call>");
    if (t2) *t2 = 0;
    printf("ui_send done bytes=%d rounds=%d\n", n, rounds);
    g_inlen = 0; g_input[0] = 0;
    draw_ui();
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    diag_open();                       /* 先开日志（/dev/sde39 由 cpio 带进来） */
    printf("\n=== AIOS init boot %s pid=%d ===\n", __TIME__, getpid());
    /* PID 1（真实 initramfs 启动时）：先挂文件系统 */
    if (getpid() == 1) {
        mkdir("/dev", 0755); mkdir("/proc", 0755); mkdir("/sys", 0755); mkdir("/tmp", 0777);
        errno = 0; int r1 = mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
        printf("mount devtmpfs rc=%d errno=%d\n", r1, errno);
        errno = 0; int r2 = mount("proc", "/proc", "proc", 0, NULL);
        printf("mount proc rc=%d errno=%d\n", r2, errno);
        errno = 0; int r3 = mount("sysfs", "/sys", "sysfs", 0, NULL);
        printf("mount sysfs rc=%d errno=%d\n", r3, errno);
    }

    /* 内核没有 devtmpfs（mount 返回 ENODEV），设备节点自己 mknod:
       DRM major 226 / card0 minor 0 ; evdev major 13 / event<N> = 64+N */
    mkdir("/dev/dri", 0755);
    mknod("/dev/dri/card0", S_IFCHR | 0666, makedev(226, 0));
    mknod("/dev/dri/renderD128", S_IFCHR | 0666, makedev(226, 128));
    mkdir("/dev/input", 0755);
    for (int i = 0; i < 16; i++) {
        char np[64];
        snprintf(np, sizeof np, "/dev/input/event%d", i);
        mknod(np, S_IFCHR | 0666, makedev(13, 64 + i));
    }
    printf("mknod: /dev/dri/card0 + 16 evdev nodes\n");

    /* USB gadget + adbd（让 PC 能 adb shell 进我们的系统） */
    setup_adb();
    start_adbd();
    bind_udc();

    /* 等 DRM 驱动就绪：open 成功才算 */
    int waited = 0, probe = -1;
    while (waited < 15000) {
        probe = open("/dev/dri/card0", O_RDWR);
        if (probe >= 0) { close(probe); break; }
        usleep(200000);
        waited += 200;
    }
    printf("card0 openable=%d (waited %d ms)\n", probe >= 0, waited);
    if (access("/dev", F_OK) == 0) {
        DIR *d = opendir("/dev/dri");
        if (d) { struct dirent *e; printf("/dev/dri:"); while ((e = readdir(d))) printf(" %s", e->d_name); printf("\n"); closedir(d); }
        else printf("/dev/dri: (none)\n");
    }

    int drm_fd = -1; u32 W = 0, H = 0;
    if (kms_setup(&drm_fd, &W, &H) < 0) { printf("kms fail -> 25s 后自动 reboot 回 Android\n"); sleep(25); sync(); reboot(RB_AUTOBOOT); for (;;) pause(); }

    int tfd = open_touch();
    int pfd = open_power();

    zh_load();

    /* ---------- 交互 UI ---------- */
    UI_W = W; UI_H = H; g_reply[0] = 0; g_inlen = 0; g_input[0] = 0;
    snprintf(g_reply, sizeof g_reply, "...");
    draw_ui();
    {
        char raw[2048];
        int n = run_llm(raw, sizeof raw, "Greet the user in one short English sentence.");
        printf("greet bytes=%d\n", n);
        if (n > 0) ui_parse_reply(raw);
        else snprintf(g_reply, sizeof g_reply, "MODEL ERROR");
    }
    draw_ui();

    int tx = -1, ty = -1;
    int touch_down = 0, tap = 0;
    long pdown = 0;
    for (;;) {
        if (tfd >= 0) {
            struct input_event ev;
            while (read(tfd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X) tx = ev.value;
                    else if (ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y) ty = ev.value;
                    else if (ev.code == ABS_MT_TRACKING_ID) {
                        if (ev.value >= 0) touch_down = 1;
                        else { if (touch_down) tap = 1; touch_down = 0; }
                    }
                }
            }
        }
        if (tap) {
            tap = 0;
            /* 候选栏 */
            if (g_pymode && g_ncand > 0 && ty >= 980 && ty < KB_Y0) {
                int idx = (tx - 40) / 40;
                if (idx >= 0 && idx < g_ncand) {
                    ui_add_uni(g_cand[idx]);
                    g_pylen = 0; g_py[0] = 0; py_refresh();
                    draw_ui();
                    continue;
                }
            }
            if (ty >= KB_Y0) {
                int row = (ty - KB_Y0) / KEY_STEP;
                int col = tx / KBL_W;
                if (col > 9) col = 9;
                if (row == 3) {
                    if (tx < 756) {                       /* SPACE：拼音模式下确认第一个候选 */
                        if (g_pymode) {
                            if (g_ncand > 0) { ui_add_uni(g_cand[0]); g_pylen = 0; g_py[0] = 0; py_refresh(); }
                            else { g_pylen = 0; g_py[0] = 0; ui_add_uni(' '); }
                        } else ui_add_uni(' ');
                    } else {                              /* ZH/EN 切换 */
                        g_pymode = !g_pymode;
                        g_pylen = 0; g_py[0] = 0; py_refresh();
                    }
                    draw_ui();
                    continue;
                }
                if (row == 1 && col == 9) {               /* <- 删除 */
                    if (g_pymode && g_pylen > 0) { g_py[--g_pylen] = 0; py_refresh(); }
                    else ui_del();
                    draw_ui();
                    continue;
                }
                if (row == 2 && col == 9) { ui_send(); continue; }
                char ch = 0;
                if (row == 0) ch = ROW0[col];
                else if (row == 1) { if (col < 9) ch = ROW1[col]; }
                else if (row == 2) { if (col < 7) ch = ROW2[col]; else if (col == 7) ch = '.'; else if (col == 8) ch = ','; }
                if (ch >= 'A' && ch <= 'Z') {
                    if (g_pymode) {
                        if (g_pylen < 24) { g_py[g_pylen++] = (char)(ch - 'A' + 'a'); g_py[g_pylen] = 0; py_refresh(); }
                    } else ui_add_uni((u32)ch);
                } else if (ch) ui_add_uni((u32)ch);
                draw_ui();
            }
        }        /* 电源键长按 >= 1.5s → reboot */
        if (pfd >= 0) {
            struct input_event pev;
            while (read(pfd, &pev, sizeof pev) == (ssize_t)sizeof pev) {
                if (pev.type == EV_KEY && pev.code == 116) {
                    if (pev.value == 1) pdown = now_ms();
                    else if (pev.value == 0 && pdown && (now_ms() - pdown) >= 1500) {
                        printf("long press POWER -> reboot\n");
                        sync();
                        reboot(RB_AUTOBOOT);
                    } else pdown = 0;
                }
            }
        }
        struct timeval tv = {0, 200000};
        fd_set fds; FD_ZERO(&fds);
        if (tfd >= 0) FD_SET(tfd, &fds);
        if (pfd >= 0) FD_SET(pfd, &fds);
        int maxfd = (tfd > pfd ? tfd : pfd) + 1;
        select(maxfd, &fds, NULL, NULL, &tv);
    }
    return 0;
}

































