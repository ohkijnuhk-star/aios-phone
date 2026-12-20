// propstub.c — LD_PRELOAD 桩：给 adbd 提供最小属性集（没有 init 的属性服务）
// build: aarch64-linux-android29-clang -shared -fPIC -O2 -o libpropstub.so propstub.c

#include <stdint.h>
#include <string.h>
#include <stddef.h>

typedef struct { const char *name; const char *value; uint32_t serial; } P;

static const P TAB[] = {
    { "sys.usb.config",             "adb", 1 },
    { "persist.sys.usb.config",     "adb", 1 },
    { "vendor.oem.sys.usb.config",  "adb", 1 },   /* OnePlus adbd 要求以 "adb" 开头 */
    { "sys.usb.ffs.ready",          "1",   1 },
    { "sys.usb.state",              "adb", 1 },
    { "ro.adb.secure",              "0",   1 },   /* 0 = 不要授权 */
    { "ro.debuggable",              "0",   1 },
    { "ro.adb.root",                "0",   1 },
    { "ro.build.type",              "user", 1 },
    { "service.adb.tcp.port",       "-1",  1 },
    { "persist.adb.nonblocking_ffs","1",   1 },
    { "ro.product.model",           "ONEPLUS A6010", 1 },
    { "ro.product.device",          "OnePlus6T", 1 },
    { "ro.product.name",            "OnePlus6T", 1 },
    { "ro.product.brand",           "OnePlus", 1 },
    { "ro.product.manufacturer",    "OnePlus", 1 },
    { "ro.serialno",                "7b882560", 1 },
    { "ro.boot.serialno",           "7b882560", 1 },
    { "ro.build.version.sdk",       "29", 1 },
    { "ro.build.version.release",   "10", 1 },
};
#define NTAB ((int)(sizeof TAB / sizeof TAB[0]))

int __system_property_get(const char *name, char *value) {
    for (int i = 0; i < NTAB; i++)
        if (!strcmp(TAB[i].name, name)) {
            size_t n = strlen(TAB[i].value);
            if (value) memcpy(value, TAB[i].value, n + 1);
            return (int)n;
        }
    if (value) value[0] = 0;
    return 0;
}

const void *__system_property_find(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < NTAB; i++)
        if (!strcmp(TAB[i].name, name)) return &TAB[i];
    return NULL;
}

void __system_property_read_callback(const void *pi,
        void (*cb)(void *, const char *, const char *, uint32_t), void *cookie) {
    if (!pi || !cb) return;
    const P *p = (const P *)pi;
    cb(cookie, p->name, p->value, p->serial);
}

int __system_property_read(const void *pi, char *name, char *value) {
    if (!pi) return 0;
    const P *p = (const P *)pi;
    if (name) strcpy(name, p->name);
    if (value) strcpy(value, p->value);
    return (int)strlen(p->value);
}

uint32_t __system_property_serial(const void *pi) {
    if (!pi) return 0;
    return ((const P *)pi)->serial;
}
