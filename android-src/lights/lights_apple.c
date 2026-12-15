/* lights.apple.so - minimal Gingerbread lights HAL for the iPhone 4 RAM port.
 * No libc: raw EABI syscalls. LIGHT_ID_BACKLIGHT only; writes the 0..255
 * brightness as "N\n" to the FIFO /dev/t4-backlight, where the root helper
 * /sbin/t4-backlight.sh sets PMU regs 0x66/0x67 (level 0..2047) and 0x68 (on/off).
 * Build: arm-eabi-gcc -O2 -fPIC -shared -nostdlib -Wl,--hash-style=sysv -lgcc */
typedef unsigned int uint32_t; typedef unsigned short uint16_t;

#define TAG(a,b,c,d) (((a)<<24)|((b)<<16)|((c)<<8)|(d))

struct hw_module_t;
struct hw_device_t;
struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *m, const char *id, struct hw_device_t **dev);
};
struct hw_module_t {
    uint32_t tag; uint16_t version_major, version_minor;
    const char *id, *name, *author;
    struct hw_module_methods_t *methods;
    void *dso;
    uint32_t reserved[32 - 7];
};
struct hw_device_t {
    uint32_t tag, version;
    struct hw_module_t *module;
    uint32_t reserved[12];
    int (*close)(struct hw_device_t *dev);
};
struct light_state_t {
    unsigned int color; int flashMode, flashOnMS, flashOffMS, brightnessMode;
};
struct light_device_t {
    struct hw_device_t common;
    int (*set_light)(struct light_device_t *dev, const struct light_state_t *st);
};

static long sys3(long n, long a, long b, long c)
{
    register long r0 asm("r0") = a, r1 asm("r1") = b, r2 asm("r2") = c, r7 asm("r7") = n;
    asm volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}
#define O_WRONLY 1
#define O_NONBLOCK 04000

static int set_backlight(struct light_device_t *dev, const struct light_state_t *st)
{
    unsigned c = st->color;
    unsigned b = ((77 * ((c >> 16) & 0xff)) + (150 * ((c >> 8) & 0xff)) + (29 * (c & 0xff))) >> 8;
    char buf[5]; int n = 0;
    if (b >= 100) buf[n++] = '0' + b / 100;
    if (b >= 10) buf[n++] = '0' + (b / 10) % 10;
    buf[n++] = '0' + b % 10; buf[n++] = '\n';
    long fd = sys3(5 /* open */, (long)"/dev/t4-backlight", O_WRONLY | O_NONBLOCK, 0);
    if (fd < 0) return 0;
    sys3(4 /* write */, fd, (long)buf, n);
    sys3(6 /* close */, fd, 0, 0);
    return 0;
}

static int dev_close(struct hw_device_t *d) { return 0; }

extern struct hw_module_t HMI;
static struct light_device_t backlight_dev;

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

static int lights_open(const struct hw_module_t *m, const char *id, struct hw_device_t **dev)
{
    if (!streq(id, "backlight")) return -22; /* -EINVAL: other lights absent */
    backlight_dev.common.tag = TAG('H','W','D','T');
    backlight_dev.common.version = 0;
    backlight_dev.common.module = (struct hw_module_t *)m;
    backlight_dev.common.close = dev_close;
    backlight_dev.set_light = set_backlight;
    *dev = &backlight_dev.common;
    return 0;
}

static struct hw_module_methods_t lights_methods = { .open = lights_open };

__attribute__((visibility("default")))
struct hw_module_t HMI = {
    .tag = TAG('H','W','M','T'),
    .version_major = 1, .version_minor = 0,
    .id = "lights",
    .name = "iPhone 4 PMU backlight",
    .author = "iphone-4-android",
    .methods = &lights_methods,
};
