/* t4-beep: userspace iPhone 4 speaker test (no kernel audio driver).
 * CS42L61 codec on I2C0 0x4a (8-bit 0x94) + A4 I2S0 @0x84500400 fed by PIO.
 * Codec writes = iOS 4.2 AppleCS42L61Audio bring-up (fn 0x80879634) + speaker
 * route (fn 0x80878988), all output mixers opened for the test.
 * usage: t4-beep [seconds] [hz] [txcon-hex]
 * Build: zig cc -target arm-linux-musleabi -mcpu=cortex_a8 -O2 -static -s */
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static volatile uint32_t *i2c, *i2s, *gpio, *clk;
#define R(b, o) (b)[(o) / 4]
static void us(long u) { struct timespec t = { u / 1000000, (u % 1000000) * 1000 }; nanosleep(&t, 0); }

static unsigned i2c_addr8 = 0x94;
static int xfer(int w, uint8_t reg, uint8_t *buf, int len) {
    R(i2c, 0x0C) = R(i2c, 0x0C); R(i2c, 0x00) = i2c_addr8 >> 1; R(i2c, 0x14) = 0;
    R(i2c, 0x10) = reg; R(i2c, 0x18) = len;
    if (w) for (int i = 0; i < len; i++) R(i2c, 0x20) = buf[i];
    R(i2c, 0x24) = (w ? 1 : 0) | 4;
    uint32_t st = 0;
    for (int t = 0; t < 2000 && !(st = R(i2c, 0x0C)); t++) us(50);
    if (!st || (st & 0x20)) { R(i2c, 0x0C) = st; fprintf(stderr, "i2c %s reg %02x\n", st ? "nack" : "timeout", reg); return -1; }
    if (!w) for (int i = 0; i < len; i++) buf[i] = R(i2c, 0x20);
    R(i2c, 0x0C) = st; return 0;
}
static uint8_t rd1(uint8_t r) { uint8_t v = 0; xfer(0, r, &v, 1); return v; }
static uint8_t rd(uint8_t r) {   /* two matching reads; flags unstable bus */
    uint8_t a = rd1(r), b;
    for (int i = 0; i < 6; i++) { b = rd1(r); if (a == b) return a; a = b; us(200); }
    fprintf(stderr, "i2c unstable reg %02x\n", r); return a;
}
static void W(uint8_t r, uint8_t v) { xfer(1, r, &v, 1); }
static void U(uint8_t r, uint8_t m, uint8_t v) { W(r, (rd(r) & ~m) | (v & m)); }

static volatile uint32_t *pmgr;
static void ncow(int n, int reg, uint32_t v, uint32_t waitmask) {   /* iOS 5.1.1 AppleS5L8930X 0x809ea120 */
    R(pmgr, reg + 16 * n) = v;
    for (int i = 0; waitmask && i < 100000 && (R(pmgr, 0x100 + 16 * n) & waitmask); i++) ;
}
/* NCO n -> MCLK f Hz (iOS 0x809ea158): CTL=en; +4=2f; +8=2f-fref; CTL|=0x400; CTL|=0xC00; wait busy(0x200) */
static void nco_set(int n, uint32_t f, uint32_t fref) {
    ncow(n, 0x100, 0x80000000, 0x40000000);
    ncow(n, 0x104, 2 * f, 0x200);
    ncow(n, 0x108, 2 * f - fref, 0x200);
    ncow(n, 0x100, 0x80000400, 0x200);
    ncow(n, 0x100, 0x80000C00, 0);
    for (int i = 0; i < 100000 && (R(pmgr, 0x100 + 16 * n) & 0x200); i++) ;
    printf("nco%d: ctl %08x inc %08x dec %08x (f %u fref %u)\n", n, R(pmgr, 0x100 + 16 * n), R(pmgr, 0x104 + 16 * n), R(pmgr, 0x108 + 16 * n), f, fref);
}

static volatile uint32_t *map(int fd, off_t pa) {
    void *p = mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, pa & ~0xfff);
    if (p == MAP_FAILED) { perror("mmap"); exit(1); }
    return (volatile uint32_t *)((char *)p + (pa & 0xfff));
}

int main(int argc, char **argv) {
    double secs = argc > 1 ? atof(argv[1]) : 3, hz = argc > 2 ? atof(argv[2]) : 440;
    uint32_t txcon = argc > 3 ? strtoul(argv[3], 0, 16) : (1u << 24) | (1u << 20) | (3u << 8) | 1;
    int lk = open("/dev/.pmutool.lock", O_CREAT | O_RDWR, 0600); if (lk >= 0) flock(lk, LOCK_EX);
    int fd = open("/dev/mem", O_RDWR | O_SYNC); if (fd < 0) { perror("/dev/mem"); return 1; }
    if (getenv("FIFOCAP")) {   /* paused TX: how many words does the FIFO really hold? */
        volatile uint32_t *s0 = map(fd, 0x84500400);
        for (int k = 1; k <= 24; k++) {
            R(s0, 0x08) = 0xC; while ((R(s0, 0x3c) >> 7) & 0x1f) ; usleep(100);   /* running; wait empty */
            for (int i = 0; i < k; i++) R(s0, 0x10) = 0;
            uint32_t st = R(s0, 0x3c); printf("wrote %2d -> level %2u (st %08x)\n", k, (st >> 7) & 0x1f, st);
        }
        R(s0, 0x08) = 0xC; return 0;
    }
    if (getenv("BITREQ")) {   /* BITREQ=chan: flip each bit of each I2S0 reg (base kept), report DMA progress */
        unsigned ch = strtoul(getenv("BITREQ"), 0, 0);
        static const unsigned offs[] = { 0x00, 0x04, 0x0c, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x28, 0x2c, 0x40, 0x44, 0x48, 0x410, 0x414, 0x418 };
        volatile uint32_t *c = map(fd, 0x87000000 + 0x1000 * (ch + 1)), *s0 = map(fd, 0x84500400);
        for (unsigned k = 0; k < sizeof offs / 4; k++) {
            uint32_t base = R(s0, offs[k]);
            for (int b = 0; b < 32; b++) {
                uint32_t sp = c[5], d0 = c[4], z0 = c[3];
                R(s0, offs[k]) = base ^ (1u << b); usleep(3000);
                uint32_t d1 = c[4], z1 = c[3];
                R(s0, offs[k]) = base; R(s0, 0x08) = 0xC;
                if (c[5] == sp && (d1 != d0 || z1 != z0)) printf("HIT +%03x bit %d (base %08x): data %08x->%08x size %08x->%08x\n", offs[k], b, base, d0, d1, z0, z1);
            }
            printf("+%03x base %08x scanned\n", offs[k], base);
        }
        return 0;
    }
    if (getenv("SCANREQ")) {   /* SCANREQ=chan: step a register (REG, default TXCOM) through 0..MAX, report DMA progress */
        unsigned ch = strtoul(getenv("SCANREQ"), 0, 0), mx = getenv("MAX") ? strtoul(getenv("MAX"), 0, 0) : 0xfff;
        unsigned long reg = getenv("REG") ? strtoul(getenv("REG"), 0, 16) : 0x84500408;
        volatile uint32_t *c = map(fd, 0x87000000 + 0x1000 * (ch + 1)), *rg = map(fd, reg);
        uint32_t keep = *rg, hits = 0;
        for (uint32_t v = 0; v <= mx; v++) {
            uint32_t sp = c[5], d0 = c[4], z0 = c[3];
            *rg = v; usleep(3000);
            uint32_t d1 = c[4], z1 = c[3];
            if (c[5] == sp && (d1 != d0 || z1 != z0)) { printf("HIT %08lx=%x: data %08x->%08x size %08x->%08x st %08x\n", reg, v, d0, d1, z0, z1, c[0]); if (++hits > 20) break; }
        }
        *rg = keep; printf("scan done (%u hits)\n", hits); return 0;
    }
    if (getenv("DMAFIX")) {   /* rewrite a pending CDMA chain to 0x40000000-based RAM addresses and restart it */
        unsigned ch = strtoul(getenv("DMAFIX"), 0, 0);
        volatile uint32_t *c = map(fd, 0x87000000 + 0x1000 * (ch + 1));
        uint32_t sp = c[5]; printf("chan %u: st %08x cfg %08x size %08x segptr %08x\n", ch, c[0], c[1], c[3], sp);
        uint32_t p = sp & 0x1fffffff;
        for (int k = 0; k < 6 && p; k++) {
            volatile uint32_t *sg = map(fd, p);
            printf("  seg@%08x next %08x flags %08x data %08x len %08x\n", p, sg[0], sg[1], sg[2], sg[3]);
            uint32_t nx = sg[0];
            if (sg[2] && sg[2] < 0x20000000) sg[2] |= 0x40000000;
            if (nx && nx < 0x20000000) sg[0] = nx | 0x40000000;
            if (sg[1] & 0x100) break;   /* FLAG_LAST */
            p = nx & 0x1fffffff;
        }
        c[5] = (sp & 0x1fffffff) | 0x40000000; c[0] = 0x1c0009;
        for (int i = 0; i < 30; i++) { usleep(10000); if (i % 5 == 0) printf("  t=%dms st %08x size %08x segptr %08x\n", i * 10, c[0], c[3], c[5]); }
        return 0;
    }
    if (getenv("POKE")) {   /* POKE="addr=val[,addr=val]" */
        char *spec = strdup(getenv("POKE")), *tok = strtok(spec, ",");
        for (; tok; tok = strtok(0, ",")) { unsigned long a = strtoul(tok, 0, 16); uint32_t v = strtoul(strchr(tok, '=') + 1, 0, 16);
            volatile uint32_t *m = map(fd, a); *m = v; printf("poke %08lx = %08x (rd %08x)\n", a, v, *m); }
        if (!getenv("PEEK")) return 0;
    }
    if (getenv("PEEK")) {   /* PEEK="addr:count[,addr:count]" hex words via /dev/mem */
        char *spec = strdup(getenv("PEEK")), *tok = strtok(spec, ",");
        for (; tok; tok = strtok(0, ",")) {
            unsigned long a = strtoul(tok, 0, 16); int n = strchr(tok, ':') ? atoi(strchr(tok, ':') + 1) : 4;
            volatile uint32_t *m = map(fd, a);
            printf("%08lx:", a); for (int i = 0; i < n; i++) printf(" %08x", m[i]); printf("\n");
        }
        return 0;
    }
    i2c = map(fd, 0x83200000); i2s = map(fd, 0x84500400);   /* page 0x84500000: +0x410 = 0x84500810 also mapped */ gpio = map(fd, 0xBFA00000); clk = map(fd, 0xBF101000);

    if (getenv("GPIOD")) { for (int o = 0x120; o <= 0x150; o += 4) printf("gpio %03x = %08x\n", o, R(gpio, o)); return 0; }
    if (getenv("JACKD")) {   /* headphone jack daemon: GPIO 0x2c bit0 (1 = plugged), debounced, runs the route script */
        const char *cmd = getenv("JACKD");   /* "1" = default route script, else the command to run */
        if (!strcmp(cmd, "1")) cmd = "/sbin/busybox sh /sbin/t4-audio-route.sh";
        static char cmdbuf[200]; snprintf(cmdbuf, sizeof cmdbuf, "%s", cmd); cmd = cmdbuf;
        unsetenv("JACKD");   /* children (route script -> t4-beep) must not become daemons too */
        int cur = -1, last = -1, same = 0;
        if (lk >= 0) flock(lk, LOCK_UN);
        for (;;) {
            int v = R(gpio, 0x2c) & 1;
            same = (v == last) ? same + 1 : 0; last = v;
            if (same >= 2 && v != cur) {   /* stable for 3 samples (~0.6 s) */
                cur = v;
                char buf[256]; snprintf(buf, sizeof buf, "%s %s", cmd, v ? "hp" : "spk");
                printf("jack %s -> %s\n", v ? "plugged" : "empty", buf); fflush(stdout);
                if (system(buf)) printf("route script failed\n");
            }
            usleep(200000);
        }
    }
    if (getenv("PMUWATCH")) {   /* PMUWATCH=reg,secs: print PMU register changes (I2C 0xE8) */
        unsigned reg = strtoul(getenv("PMUWATCH"), 0, 16); int secs = strchr(getenv("PMUWATCH"), ',') ? atoi(strchr(getenv("PMUWATCH"), ',') + 1) : 20;
        i2c_addr8 = 0xE8; int prev = -1; struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (;;) { clock_gettime(CLOCK_MONOTONIC, &t); double el = t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9; if (el > secs) break;
            uint8_t v = 0; if (!xfer(0, reg, &v, 1) && v != prev) { printf("%5.1fs pmu %02x = %02x\n", el, reg, v); fflush(stdout); prev = v; }
            usleep(150000); }
        i2c_addr8 = 0x94; return 0;
    }
    if (getenv("TXDMA")) { printf("txcom %08x -> 0xe\n", R(i2s, 0x08)); R(i2s, 0x08) = 0xE; return 0; }   /* unstick a stalled CDMA stream */
    if (getenv("MIKEY")) {   /* MIKEY=34[,secs]: write Mikey (0x72) reg1 = mode, then poll regs 0x00-0x0f, print changes */
        unsigned mode = strtoul(getenv("MIKEY"), 0, 16); int secs = strchr(getenv("MIKEY"), ',') ? atoi(strchr(getenv("MIKEY"), ',') + 1) : 20;
        i2c_addr8 = 0x72;
        if (mode != 0xff) { uint8_t v = mode; xfer(1, 0x01, &v, 1); }
        uint8_t prev[16]; for (int r = 0; r < 15; r++) { prev[r] = 0; xfer(0, r, &prev[r], 1); }
        printf("mikey mode %02x:", mode); for (int r = 0; r < 16; r++) printf(" %02x", prev[r]); printf("\n"); fflush(stdout);
        struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (;;) {
            clock_gettime(CLOCK_MONOTONIC, &t); double el = t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9;
            if (el > secs) break;
            for (int r = 0; r < 15; r++) { uint8_t v = 0; if (xfer(0, r, &v, 1)) continue;
                if (v != prev[r]) { printf("%5.1fs mikey %02x: %02x -> %02x\n", el, r, prev[r], v); prev[r] = v; } }
            fflush(stdout); usleep(300000);
        }
        i2c_addr8 = 0x94; return 0;
    }
    if (getenv("PMUIRQ")) {   /* poll PMU 0x00-0x0f (IRQ status, read-to-clear) + Mikey 0x00-0x0f, print changes */
        int n = atoi(getenv("PMUIRQ")); uint8_t prev[32]; memset(prev, 0xee, sizeof prev);
        struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int k = 0; k < n; k++) {
            uint8_t v[32];
            i2c_addr8 = 0xE8; for (int r = 0; r < 16; r++) { v[r] = 0; xfer(0, r, &v[r], 1); }
            i2c_addr8 = 0x72; for (int r = 0; r < 16; r++) { v[16 + r] = 0; xfer(0, r, &v[16 + r], 1); }
            i2c_addr8 = 0x94;
            clock_gettime(CLOCK_MONOTONIC, &t); double el = t.tv_sec - t0.tv_sec + (t.tv_nsec - t0.tv_nsec) / 1e9;
            for (int r = 0; r < 32; r++) if (v[r] != prev[r] && (k == 0 || 1)) {
                if (k) printf("%5.1fs %s%02x %02x -> %02x\n", el, r < 16 ? "pmu" : "mikey", r & 15, prev[r], v[r]);
                prev[r] = v[r];
            }
            fflush(stdout); usleep(300000);
        }
        return 0;
    }
    if (getenv("JACKSNAP")) {   /* read-only snapshot: codec 00-7f, Mikey (0x72) 00-3f, GPIO pad regs; one "k v" per line */
        for (int r = 0; r < 0x80; r++) printf("c%02x %02x\n", r, rd(r));
        i2c_addr8 = 0x72; for (int r = 0; r < 0x40; r++) { uint8_t v = 0; int e = xfer(0, r, &v, 1); printf("m%02x %s%02x\n", r, e ? "!" : "", v); }
        i2c_addr8 = 0xE8; for (int r = 0; r < 0x100; r++) { uint8_t v = 0; int e = xfer(0, r, &v, 1); printf("p%02x %s%02x\n", r, e ? "!" : "", v); }
        i2c_addr8 = 0x94;
        for (int o = 0; o < 0x2c0; o += 4) printf("g%03x %08x\n", o, R(gpio, o));
        return 0;
    }
    if (getenv("WREG")) {   /* WREG="07=ce,d50,67=00": codec writes / dNN ms delays, no reset or init (safe while streaming) */
        char *spec = strdup(getenv("WREG")), *tok = strtok(spec, ",");
        for (; tok; tok = strtok(0, ",")) {
            if (tok[0] == 'd') { usleep(atoi(tok + 1) * 1000); continue; }
            unsigned r = strtoul(tok, 0, 16), v = strtoul(strchr(tok, '=') + 1, 0, 16); W(r, v);
        }
        if (!getenv("RDREG")) return 0;
    }
    if (getenv("RDREG")) {   /* read codec regs only: no NCO/reset/init (safe while streaming) */
        char *spec = strdup(getenv("RDREG")), *tok = strtok(spec, ",");
        for (; tok; tok = strtok(0, ",")) { unsigned r = strtoul(tok, 0, 16); printf("%02x=%02x ", r, rd(r)); }
        printf("\n"); return 0;
    }
    pmgr = map(fd, 0xBF100000);
    {   /* NCO_REF0 (PMGR+0x60) src 2 = EPLL, div field; EPLL = M*48MHz/(P<<S) */
        uint32_t e = R(pmgr, 0x10), r0 = R(pmgr, 0x60);
        uint64_t epll = (uint64_t)((e >> 3) & 0x3ff) * 48000000 / (((e >> 14) & 0x3f) << (e & 7));
        uint32_t div = r0 & 0x1f, fref = (uint32_t)(epll / (div ? div : 1));
        uint32_t mclk = getenv("MCLK") ? strtoul(getenv("MCLK"), 0, 0) : 11289600;  /* NCO0 = codec MCLK AND A4 I2S clock (no divider: word rate = NCO/16) */
        printf("epll %llu nco_ref0 %08x fref %u\n", (unsigned long long)epll, r0, fref);
        nco_set(0, mclk, fref);
        if (getenv("NCO1")) nco_set(1, strtoul(getenv("NCO1"), 0, 0), fref);
        if (getenv("NCO2")) nco_set(2, strtoul(getenv("NCO2"), 0, 0), fref);
    }
    R(gpio, 0x38) = 0x212; us(5000);               /* pulse codec reset */
    R(gpio, 0x38) = 0x213;                          /* codec out of reset */
    printf("gate21 %08x gate72 %08x gate73 %08x gate74 %08x\n", R(clk, 0x10 + 0x21 * 4), R(clk, 0x10 + 0x72 * 4), R(clk, 0x10 + 0x73 * 4), R(clk, 0x10 + 0x74 * 4));
    R(clk, 0x94) = 0x20F; us(1000);                 /* clock gate 0x21 */
    if (!getenv("NOG72")) { R(clk, 0x10 + 0x72 * 4) = 0x20F; us(1000); }   /* DT i2s0 clock-gates = 0x72 */
    printf("after: gate72 %08x\n", R(clk, 0x10 + 0x72 * 4));
    us(10000);
    printf("codec id %02x %02x %02x\n", rd(1), rd(2), rd(3));
    if (getenv("RDUMP")) { for (int r = 0; r < 0x80; r++) printf("%02x %02x\n", r, rd(r)); return 0; }
    if (getenv("IOSREGS")) {   /* replay the codec state captured from iOS 6.1.3 while music played (ios-capture/, snap-1) */
        static const unsigned char tab[] = {
            0x06,0xfe, 0x07,0xc7, 0x08,0x00, 0x09,0x03, 0x0a,0x10, 0x0b,0x00, 0x0c,0x15, 0x0d,0x80, 0x0e,0x00, 0x0f,0x00, 0x10,0x8a, 0x11,0x06,
            0x12,0x08, 0x13,0x08, 0x14,0x08, 0x15,0x98, 0x16,0x98, 0x17,0x98, 0x18,0x00, 0x19,0x00, 0x1a,0x00, 0x1b,0x7c, 0x1c,0xff, 0x1d,0x00,
            0x1e,0x00, 0x1f,0x00, 0x20,0x34, 0x21,0x34, 0x22,0x75, 0x23,0x00, 0x24,0x80, 0x25,0x00, 0x26,0x81, 0x27,0x81, 0x28,0x00, 0x29,0x00,
            0x2a,0x00, 0x2b,0x00, 0x2c,0x00, 0x2d,0x7f, 0x2e,0x00, 0x2f,0x00, 0x30,0x7f, 0x31,0x00, 0x32,0x00, 0x33,0x3f, 0x34,0x00, 0x35,0x00,
            0x36,0x3f, 0x37,0x00, 0x38,0x00, 0x39,0x3f, 0x3a,0x00, 0x3b,0x00, 0x3c,0x00, 0x3d,0x3f, 0x3e,0x00, 0x3f,0x00, 0x40,0x00, 0x41,0x18,
            0x42,0x3f, 0x43,0x3f, 0x44,0x00, 0x45,0x00, 0x46,0x3f, 0x47,0x3f, 0x48,0x3f, 0x49,0x3f, 0x4a,0x3f, 0x4b,0x3f, 0x4c,0x3f, 0x4d,0x3f,
            0x6a,0x00, 0x6f,0x04 };
        static unsigned char tabm[sizeof tab]; memcpy(tabm, tab, sizeof tab);
        if (getenv("R0AV")) for (unsigned i = 0; i < sizeof tabm; i += 2) if (tabm[i] == 0x0a) tabm[i + 1] = strtoul(getenv("R0AV"), 0, 16);
        if (getenv("SPK")) {   /* iOS 6.1.3 speaker capture (ios-capture/codec-speaker-music.txt): diff vs headphones */
            static const unsigned char spk[] = { 0x07,0xce, 0x1b,0x5f, 0x1c,0x00, 0x21,0x00, 0x22,0x82, 0x44,0x3f, 0x45,0x3f };
            for (unsigned j = 0; j < sizeof spk; j += 2) for (unsigned i = 0; i < sizeof tabm; i += 2) if (tabm[i] == spk[j]) tabm[i + 1] = spk[j + 1];
        }
        #define tab tabm
        if (!getenv("NOUNLOCK")) { W(0x00, 0x99); W(0x7e, 0xa6); W(0x7f, 0x6b); W(0x00, 0x00); }
        if (getenv("SPKHID")) {   /* iOS route (speaker branch) hidden amp sequence - BEFORE the table: it resets regs */
            W(0x00, 0x99); W(0x7e, 0x9f); W(0x7f, 0xb6); us(400); W(0x7f, 0x36); W(0x00, 0x00); us(250);
        }
        W(0x06, 0xff);   /* keep powered down while configuring */
        for (unsigned i = 2; i < sizeof tab; i += 2) W(tab[i], tab[i + 1]);
        if (getenv("SPKDEFER")) {   /* staged bring-up: keep speaker power + mixer off; caller enables them while streaming */
            for (unsigned i = 0; i < sizeof tabm; i += 2) if (tabm[i] == 0x07) tabm[i + 1] = 0xc7;
        } else if (getenv("SPK")) {
            W(0x67, 0x00);   /* speaker mixer open (iOS: 3f -> 00) */
            printf("spk: 67=%02x 07=%02x 1b=%02x 44=%02x\n", rd(0x67), rd(0x07), rd(0x1b), rd(0x44));
        }
        if (getenv("SPKMUTE")) { R(gpio, 0x284) = strtoul(getenv("SPKMUTE"), 0, 16); printf("spkr_mute gpio 0x284 = %s\n", getenv("SPKMUTE")); }
        us(5000); W(0x06, 0xfe); us(50000);
        int bad = 0;
        for (int pass = 0; pass < 6; pass++) {   /* verify + rewrite: the codec sometimes drops/reverts writes */
            bad = 0;
            for (unsigned i = 0; i < sizeof tab; i += 2) {
                if (tab[i] == 0x6f) continue;   /* 0x6f is a read-only status (04 = clocked/streaming) */
                uint8_t r = rd(tab[i]);
                if (r != tab[i + 1]) { bad++; W(tab[i], tab[i + 1]); if (pass == 5) printf("reg %02x = %02x (want %02x)\n", tab[i], r, tab[i + 1]); }
            }
            if (getenv("SPK") && !getenv("SPKDEFER") && rd(0x67) != 0x00) { bad++; W(0x67, 0x00); }
            if (!bad) { printf("codec table verified on pass %d\n", pass); break; }
            us(2000);
        }
        #undef tab
        printf("iosregs written, %d mismatches\n", bad);
        if (getenv("PROBE6F")) {   /* run the port ~0.3 s, sample 0x6f */
            uint32_t tc = getenv("TXCON") ? strtoul(getenv("TXCON"), 0, 16) : 0x03000081;
            uint32_t txwas = R(i2s, 0x08);   /* bit 1 = CDMA requests: snd-t4audio is streaming, give them back below or it stalls */
            R(i2s, 0x08) = 1; R(i2s, 0x410) = 0xE8000300; R(i2s, 0x04) = tc; R(i2s, 0x30) = 0x1000; R(i2s, 0x34) = 0; R(i2s, 0x40) = 0;
            R(i2s, 0x00) = 0x181; R(i2s, 0x00) = 0x1a1; R(i2s, 0x08) = (txwas & 2) ? 0xE : 0xC;
            if (getenv("INITONLY")) { printf("t4-audio-init: codec+I2S0 running (6f=%02x), ready for /dev/t4audio\n", rd(0x6f)); return 0; }
            if (getenv("PROBETONE")) {   /* same setup, continuous sine, no I2C in the loop */
                double hz = getenv("HZ") ? atof(getenv("HZ")) : 440, secs = getenv("SECS") ? atof(getenv("SECS")) : 8, ph = 0, st = 2 * M_PI * hz / 44100;
                struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); long n = 0; double el;
                do { for (int g = 0; g < 64 && ((R(i2s, 0x3c) >> 7) & 0x1f) < 12; g++) { int16_t x = (int16_t)(sin(ph) * 10000); ph += st; if (ph > 2 * M_PI) ph -= 2 * M_PI;
                         R(i2s, 0x10) = ((uint32_t)(uint16_t)x << 16) | (uint16_t)x; n++; }
                     clock_gettime(CLOCK_MONOTONIC, &b); el = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9; } while (el < secs);
                printf("tone: %ld words in %.1f s (%.0f/s), 6f=%02x\n", n, el, n / el, rd(0x6f)); R(i2s, 0x08) = 1; return 0;
            }
            int seen = 0; uint8_t vals = 0;
            for (int k = 0; k < 60; k++) { for (int g = 0; g < 400; g++) if (((R(i2s, 0x3c) >> 7) & 0x1f) < 12) R(i2s, 0x10) = 0x10001000; else break;
                uint8_t x = rd(0x6f); vals |= x; if (x & 4) seen++; us(5000); }
            printf("PROBE 0a=%02x mclk=%s: 6f bits seen %02x, 04 in %d/60 samples\n", rd(0x0a), getenv("MCLK") ? getenv("MCLK") : "?", vals, seen);
            R(i2s, 0x08) = 1; return 0;
        }
        goto play;
    }
    if (getenv("IOS")) {   /* exact iOS 5.1.1 order: 80ab00d4 bring-up + 80aaf210 rate + 80ab0654 route (HP/spk mixers) */
        int cmaster = getenv("CMASTER") != 0;
        U(0x06, 0x80, 0x00); U(0x0a, 0x3f, getenv("PR0A") ? strtoul(getenv("PR0A"), 0, 16) : 0x18);
        U(0x1b, 0x40, 0x40); U(0x10, 0x80, 0x00); W(0x22, 0xc4); W(0x24, 0xc4);
        U(0x06, 0x01, 0x00); U(0x07, 0x0a, 0x00);
        if (cmaster) U(0x0c, 0xff, 0x93); else U(0x0c, 0x80, 0x00);
        U(0x10, 0x80, 0x80); U(0x1b, 0x05, 0x05); U(0x11, 0x04, 0x04); U(0x41, 0x18, 0x18);
        W(0x00, 0x99); W(0x7e, 0xa6); W(0x7f, 0x6b); W(0x00, 0x00);
        U(0x26, 0x03, 0x01); U(0x27, 0x03, 0x03); us(2000);
        /* route */
        U(0x12, 0x20, 0x20); U(0x13, 0x20, 0x20); U(0x11, 0x08, 0x08); U(0x14, 0x20, 0x20);
        U(0x06, 0x5e, 0x00); W(0x6a, 0x22);
        W(0x00, 0x99); W(0x7e, 0x9f); W(0x7f, 0xb6); us(400); W(0x7f, 0x36); W(0x00, 0x00); us(250);
        W(0x5a, 0x00); W(0x5b, 0x00); W(0x5e, 0x00); W(0x5f, 0x00);
        W(0x52, 0x00); W(0x53, 0x00); W(0x56, 0x00); W(0x57, 0x00);
        U(0x07, 0x40, 0x40);
        printf("ios seq: 06=%02x 07=%02x 0a=%02x 0c=%02x 10=%02x 11=%02x 6a=%02x\n", rd(6), rd(7), rd(0x0a), rd(0x0c), rd(0x10), rd(0x11), rd(0x6a));
        goto play;
    }
    /* iOS bring-up */
    U(0x06, 0x80, 0x00); U(0x0a, 0x3f, 0x10); U(0x1b, 0x40, 0x40); U(0x10, 0x80, 0x00);
    W(0x22, 0xc4); W(0x24, 0xc4);
    U(0x06, 0x01, 0x00); U(0x07, 0x0a, 0x00);
    U(0x10, 0x80, 0x80); U(0x1b, 0x05, 0x05); U(0x11, 0x04, 0x04); U(0x41, 0x18, 0x18);
    W(0x00, 0x99); W(0x7e, 0xa6); W(0x7f, 0x6b); W(0x00, 0x00);
    U(0x26, 0x03, 0x01); U(0x27, 0x03, 0x03);
    /* speaker route: power outputs, open all output mixers */
    U(0x06, 0x5e, 0x08); U(0x07, 0x40, 0x40); U(0x13, 0x20, 0x20); U(0x11, 0x08, 0x08);
    int opened = 0;   /* open every mixer attenuation (0x3f = mute) in the mixer block */
    for (int r = 0x30; r <= 0x69; r++) if (rd(r) == 0x3f) { W(r, 0x00); opened++; }
    printf("opened %d mixer regs; 6a was %02x\n", opened, rd(0x6a));
    if (!getenv("NOHID")) {   /* iOS 5.1.1 route 0x80ab084a: hidden amp sequence */
        W(0x00, 0x99); W(0x7e, 0x9f); W(0x7f, 0xb6); us(400); W(0x7f, 0x36); W(0x00, 0x00); us(250);
    }
    if (getenv("PR0A")) { W(0x0a, (rd(0x0a) & ~0x3f) | strtoul(getenv("PR0A"), 0, 16)); printf("0a=%02x\n", rd(0x0a)); }
    if (getenv("PR0C")) { W(0x0c, strtoul(getenv("PR0C"), 0, 16)); printf("0c=%02x\n", rd(0x0c)); }
    if (getenv("PR07")) { W(0x07, strtoul(getenv("PR07"), 0, 16)); printf("07=%02x\n", rd(0x07)); }
    play:
    R(gpio, 0x284) = 0x212;                         /* spkr_mute low */
    printf("pwr 06=%02x 07=%02x 08=%02x\n", rd(6), rd(7), rd(8));
    /* I2S0 TX by PIO */
    /* iOS 5.1.1 AppleSamsungI2S config from DT i2s0/audio0 'reg' = 180 0 03000081 4 1000 4 e8000300 0 */
    uint32_t c410 = getenv("X410") ? strtoul(getenv("X410"), 0, 16) : 0xE8000300;
    uint32_t clkcon = getenv("CLKCON") ? strtoul(getenv("CLKCON"), 0, 16) : 0x181;
    uint32_t txcom = getenv("TXCOM") ? strtoul(getenv("TXCOM"), 0, 16) : 0xC;
    if (getenv("IDROID")) { R(i2s, 0x04) = txcon; R(i2s, 0x00) = 1; }
    else {
        R(i2s, 0x410) = c410;
        R(i2s, 0x04) = getenv("TXCON") ? strtoul(getenv("TXCON"), 0, 16) : 0x03000081;
        R(i2s, 0x30) = 0x1000; R(i2s, 0x08) = 0; R(i2s, 0x34) = 0; R(i2s, 0x40) = 0;
        R(i2s, 0x00) = clkcon;
        R(i2s, 0x00) = clkcon | 0x20;
    }
    R(i2s, 0x08) = txcom;
    printf("i2s clkcon %08x txcon %08x txcom %08x status %08x\n", R(i2s, 0), R(i2s, 4), R(i2s, 8), R(i2s, 0x3c));
    if (getenv("PADIN")) {   /* codec-master config, sample each pad as GPIO input: toggles = clock driven by codec */
        if (getenv("R0A")) W(0x0a, strtoul(getenv("R0A"), 0, 16));
        if (getenv("R0C")) W(0x0c, strtoul(getenv("R0C"), 0, 16));
        if (getenv("R07")) W(0x07, strtoul(getenv("R07"), 0, 16));
        us(10000);
        int plo = getenv("PLO") ? strtoul(getenv("PLO"), 0, 16) : 0x100, phi = getenv("PHI") ? strtoul(getenv("PHI"), 0, 16) : 0x16c;
        for (int pin = plo; pin <= phi; pin += 4) {
            uint32_t sv = R(gpio, pin);
            if (getenv("FUNCONLY") && ((sv & 0x70) == 0x10 || (sv & 0x70) == 0x00 || (sv & 0xff) == 0x1e)) continue;   /* skip plain GPIO in/out + 0x1e */
            R(gpio, pin) = 0x210; us(200);
            long tg = 0, hi = 0; uint32_t prev = R(gpio, pin) & 1;
            for (long i = 0; i < 50000; i++) { uint32_t v = R(gpio, pin) & 1; hi += v; if (v != prev) tg++; prev = v; }
            R(gpio, pin) = sv;
            printf("pad %03x (cfg %03x): toggles %ld high %ld/50000\n", pin, sv, tg, hi);
        }
        return 0;
    }
    if (getenv("PADW")) {   /* watch pad registers for toggling bits (live pin level?) */
        if (getenv("R0A")) W(0x0a, strtoul(getenv("R0A"), 0, 16));
        if (getenv("R0C")) W(0x0c, strtoul(getenv("R0C"), 0, 16));
        if (getenv("TXCON")) { R(i2s, 0x08) = 1; R(i2s, 0x04) = strtoul(getenv("TXCON"), 0, 16); R(i2s, 0) = 0x181; R(i2s, 0) = 0x1a1; }
        R(i2s, 0x08) = 0xC;
        int lo = 0x000, hi = 0x2bc; static uint32_t first[256], chg[256], orb[256];
        for (int p = lo; p <= hi; p += 4) first[p / 4] = R(gpio, p);
        for (int it = 0; it < 3000; it++) {
            for (int p = lo; p <= hi; p += 4) { uint32_t v = R(gpio, p); if (v != first[p / 4]) { chg[p / 4]++; orb[p / 4] |= v ^ first[p / 4]; } }
            if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) for (int k = 0; k < 4; k++) R(i2s, 0x10) = 0x55aa33cc;
        }
        for (int p = lo; p <= hi; p += 4) if (chg[p / 4]) printf("pad %03x base %08x changed %u/3000 bits %08x\n", p, first[p / 4], chg[p / 4], orb[p / 4]);
        printf("padw done\n"); return 0;
    }
    if (getenv("PADS")) {   /* A4 master: force each pad to GPIO-low, does LRCK (status bit0) stop? */
        R(i2s, 0x08) = 0xC;
        for (int pin = 0x100; pin <= 0x16c; pin += 4) {
            uint32_t sv = R(gpio, pin); R(gpio, pin) = 0x212; us(500);
            long tg = 0; uint32_t prev = R(i2s, 0x3c);
            for (long i = 0; i < 30000; i++) { uint32_t st = R(i2s, 0x3c); if ((st ^ prev) & 1) tg++; prev = st; if (((st >> 7) & 0x1f) < 4) R(i2s, 0x10) = 0; }
            R(gpio, pin) = sv;
            printf("pad %03x (was %03x): %ld toggles\n", pin, sv, tg);
        }
        return 0;
    }
    if (getenv("REC")) {   /* RX test: A4 master clocks, read RX FIFO (+0x38), stats per RXCOM value */
        static const uint32_t rc[] = { 0x4, 0xC, 0x6, 0xE, 0x14, 0x1C };
        if (getenv("R0A")) W(0x0a, strtoul(getenv("R0A"), 0, 16));
        if (getenv("R07")) W(0x07, strtoul(getenv("R07"), 0, 16));
        if (getenv("R08")) W(0x08, strtoul(getenv("R08"), 0, 16));
        if (getenv("R06")) W(0x06, strtoul(getenv("R06"), 0, 16)); else W(0x06, rd(0x06) & ~0xa0);
        us(20000); printf("rec: 06=%02x 07=%02x 08=%02x 0a=%02x 0c=%02x\n", rd(6), rd(7), rd(8), rd(0x0a), rd(0x0c));
        for (unsigned k = 0; k < sizeof rc / 4; k++) {
            R(i2s, 0x34) = 1; R(i2s, 0x30) = getenv("RXCON") ? strtoul(getenv("RXCON"), 0, 16) : 0x1000; R(i2s, 0x34) = rc[k];
            long n = 0, nz = 0, tries = 0; uint32_t first = 0, x = 0, mn = ~0u, mx = 0;
            struct timespec a, c; double dt; clock_gettime(CLOCK_MONOTONIC, &a);
            do { uint32_t st = R(i2s, 0x3c); tries++;
                 if (((st >> 12) & 0x1f) || ((st >> 17) & 0x1f) || 1) { x = R(i2s, 0x38); n++; if (x) { nz++; if (!first) first = x; } if (x < mn) mn = x; if (x > mx) mx = x; }
                 if (((st >> 7) & 0x1f) < 4) R(i2s, 0x10) = 0;
                 clock_gettime(CLOCK_MONOTONIC, &c); dt = c.tv_sec - a.tv_sec + (c.tv_nsec - a.tv_nsec) / 1e9; } while (dt < 0.3);
            printf("rxcom %02x: reads %ld nonzero %ld first %08x min %08x max %08x st %08x rxcon %08x\n", rc[k], n, nz, first, mn, mx, R(i2s, 0x3c), R(i2s, 0x30));
        }
        return 0;
    }
    if (getenv("LSCAN")) {   /* codec master base; flip each bit, detect LRCK toggles on A4 status bit0 */
        R(i2s, 0x08) = 1; R(i2s, 0x04) = 0x03000099; R(i2s, 0) = 0x181; R(i2s, 0) = 0x1a1; R(i2s, 0x08) = 0xC;
        W(0x0c, 0x93); W(0x07, 0x00); if (getenv("R0A")) W(0x0a, strtoul(getenv("R0A"), 0, 16));
        int lo = getenv("LO") ? strtoul(getenv("LO"), 0, 16) : 0x04, hi = getenv("HI") ? strtoul(getenv("HI"), 0, 16) : 0x2f;
        for (int r = lo; r <= hi; r++) for (int b = (r == lo ? -1 : 0); b < 8; b++) {
            if (r == 0x0c && b >= 0 && b != 7) continue;
            if (r == 0x06 && b == 2) continue;
            uint8_t o = rd(r); if (b >= 0) W(r, o ^ (1 << b)); us(3000);
            long tg = 0; uint32_t prev = R(i2s, 0x3c);
            for (long i = 0; i < 20000; i++) { uint32_t st = R(i2s, 0x3c); if ((st ^ prev) & 1) tg++; prev = st; if (((st >> 7) & 0x1f) < 4) R(i2s, 0x10) = 0; }
            if (tg > 20) printf("HIT reg %02x bit %d (%02x->%02x): %ld toggles\n", r, b, o, b >= 0 ? o ^ (1 << b) : o, tg);
            if (b >= 0) W(r, o);
        }
        printf("lscan done\n"); return 0;
    }
    if (getenv("LRCK")) {   /* count status-bit toggles in 200 ms, keeping FIFO fed */
        if (getenv("R0A")) W(0x0a, strtoul(getenv("R0A"), 0, 16));
        if (getenv("R0C")) W(0x0c, strtoul(getenv("R0C"), 0, 16));
        if (getenv("TXCON")) { R(i2s, 0x08) = 1; R(i2s, 0x04) = strtoul(getenv("TXCON"), 0, 16); R(i2s, 0) = 0x181; R(i2s, 0) = 0x1a1; }
        R(i2s, 0x08) = 0xC; us(5000);
        if (getenv("R0E")) W(0x0e, strtoul(getenv("R0E"), 0, 16));
        if (getenv("R10")) W(0x10, strtoul(getenv("R10"), 0, 16));
        if (getenv("R07")) W(0x07, strtoul(getenv("R07"), 0, 16));
        us(5000);
        printf("0a=%02x 0c=%02x 0e=%02x 10=%02x 07=%02x txcon %08x\n", rd(0x0a), rd(0x0c), rd(0x0e), rd(0x10), rd(0x07), R(i2s, 4));
        for (int bit = 0; bit < 16; bit++) {
            struct timespec a, c; long tg = 0, it = 0; double dt; uint32_t prev = R(i2s, 0x3c);
            clock_gettime(CLOCK_MONOTONIC, &a);
            do { uint32_t st = R(i2s, 0x3c); if (((st >> 7) & 0x1f) < 4) for (int k = 0; k < 4; k++) R(i2s, 0x10) = 0;
                 if ((st ^ prev) & (1u << bit)) tg++; prev = st; it++;
                 if (!(it & 255)) { clock_gettime(CLOCK_MONOTONIC, &c); dt = c.tv_sec - a.tv_sec + (c.tv_nsec - a.tv_nsec) / 1e9; if (dt > 0.2) break; } } while (1);
            if (tg) printf("status bit %2d: %.0f toggles/s (poll %.0f/s)\n", bit, tg / dt, it / dt);
        }
        return 0;
    }
    if (getenv("MOSWEEP")) {   /* codec master; vary A4 CLKCON/TXCON top bits for MCLK-out */
        W(0x0c, 0x93); W(0x0d, 0x80);
        static const uint32_t cc[] = { 0x001, 0x081, 0x101, 0x181, 0x003, 0x183, 0x185, 0x105, 0x085 };
        static const uint32_t tx[] = { 0x00000099, 0x01000099, 0x02000099, 0x03000099, 0x03000019, 0x03000018, 0x03000098 };
        for (unsigned i = 0; i < sizeof cc / 4; i++) for (unsigned j = 0; j < sizeof tx / 4; j++) {
            R(i2s, 0x08) = 1; R(i2s, 0x04) = tx[j]; R(i2s, 0x00) = cc[i]; R(i2s, 0x00) = cc[i] | 0x20; us(3000); R(i2s, 0x08) = 0xC;
            struct timespec a, c; long w = 0; double dt; clock_gettime(CLOCK_MONOTONIC, &a);
            do { if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) { for (int k = 0; k < 4; k++) R(i2s, 0x10) = 0; w += 4; }
                 clock_gettime(CLOCK_MONOTONIC, &c); dt = c.tv_sec - a.tv_sec + (c.tv_nsec - a.tv_nsec) / 1e9; } while (dt < 0.02);
            if (w / dt > 400) printf("HIT clk %03x tx %08x: %.0f/s\n", cc[i], tx[j], w / dt);
        }
        printf("mosweep done\n"); return 0;
    }
    if (getenv("PSWEEP")) {   /* codec master (0c=93), A4 slave: per-pin function sweep */
        static const uint32_t fn[] = { 0x210, 0x220, 0x230, 0x240, 0x250, 0x260, 0x270 };
        W(0x0c, 0x93); W(0x0d, 0x80);
        R(i2s, 0x04) = 0x03000099; R(i2s, 0x00) = 0x181; R(i2s, 0x00) = 0x1a1;
        for (int pin = 0x12c; pin <= 0x140; pin += 4) {
            uint32_t sv = R(gpio, pin);
            for (unsigned k = 0; k < 7; k++) {
                R(gpio, pin) = fn[k]; us(2000); R(i2s, 0x08) = 1; R(i2s, 0x08) = 0xC;
                struct timespec a, c; long w = 0; double dt; clock_gettime(CLOCK_MONOTONIC, &a);
                do { if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) { for (int i = 0; i < 4; i++) R(i2s, 0x10) = 0; w += 4; }
                     clock_gettime(CLOCK_MONOTONIC, &c); dt = c.tv_sec - a.tv_sec + (c.tv_nsec - a.tv_nsec) / 1e9; } while (dt < 0.02);
                printf("pin %03x=%03x: %.0f/s%s", pin, fn[k], w / dt, k == 6 ? "\n" : "  ");
            }
            R(gpio, pin) = sv;
        }
        return 0;
    }
    if (getenv("MDIFF")) {   /* codec regs with NCO0 running vs stopped */
        uint8_t a[128], b[128];
        if (getenv("R0C")) W(0x0c, strtoul(getenv("R0C"), 0, 16));
        us(20000); for (int r = 0; r < 128; r++) a[r] = rd(r);
        R(pmgr, 0x100) = 0; us(20000); for (int r = 0; r < 128; r++) b[r] = rd(r);
        for (int r = 0; r < 128; r++) if (a[r] != b[r]) printf("reg %02x: nco on %02x off %02x\n", r, a[r], b[r]);
        for (int r = 0x5c; r < 0x80; r++) printf("%02x=%02x%s", r, a[r], (r & 7) == 7 ? "\n" : " ");
        printf("mdiff done\n"); return 0;
    }
    if (getenv("CSCAN")) {   /* flip each codec bit 0x04..0x2f, A4 slave: does a bit clock appear? */
        R(i2s, 0x04) = 0x03000099; R(i2s, 0x00) = 0x181; R(i2s, 0x00) = 0x1a1;
        if (getenv("R0C")) W(0x0c, strtoul(getenv("R0C"), 0, 16));
        for (int r = 0x04; r <= 0x2f; r++) for (int b = 0; b < 8; b++) { if (getenv("R0C") && r == 0x0c) continue;
            uint8_t o = rd(r); W(r, o ^ (1 << b)); us(3000);
            R(i2s, 0x08) = 1; R(i2s, 0x08) = 0xC;
            struct timespec a, c; long w = 0; clock_gettime(CLOCK_MONOTONIC, &a); double dt;
            do { if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) { for (int i = 0; i < 4; i++) R(i2s, 0x10) = 0; w += 4; }
                 clock_gettime(CLOCK_MONOTONIC, &c); dt = c.tv_sec - a.tv_sec + (c.tv_nsec - a.tv_nsec) / 1e9; } while (dt < 0.01);
            if (w / dt > 1000) printf("HIT reg %02x bit %d (%02x->%02x): %.0f words/s\n", r, b, o, o ^ (1 << b), w / dt);
            W(r, o); fflush(stdout);
        }
        printf("scan done\n"); return 0;
    }
    if (getenv("DSWEEP")) {   /* +0x40 = bit-clock divider? measure word rate */
        static const uint32_t dv[] = { 0, 2, 16, 32, 64, 256 };
        for (unsigned k = 0; k < sizeof dv / 4; k++) {
            uint32_t cc = getenv("CC") ? strtoul(getenv("CC"), 0, 16) : 0x181;
            if (getenv("TXCON")) R(i2s, 0x04) = strtoul(getenv("TXCON"), 0, 16);
            R(i2s, 0x08) = 1; R(i2s, 0x40) = dv[k]; R(i2s, 0x00) = cc; R(i2s, 0x00) = cc | 0x20; us(3000); R(i2s, 0x08) = 0xC;
            struct timespec a, b; long w = 0, spins = 0; clock_gettime(CLOCK_MONOTONIC, &a);
            while (w < 400 && spins < 300000) { spins++; if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) { for (int i = 0; i < 4; i++) R(i2s, 0x10) = 0; w += 4; } }
            clock_gettime(CLOCK_MONOTONIC, &b); double dt = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9;
            printf("clk %08x +40 = %08x (rd %08x): %.0f words/s\n", R(i2s, 0), dv[k], R(i2s, 0x40), w / dt);
        }
        R(i2s, 0x40) = 0; return 0;
    }
    if (getenv("MASTER")) {   /* codec as bit-clock master on each port, A4 slave (TXCON bit20): drain rate */
        static const uint8_t mm[4] = { 0, 0x0d, 0x0f, 0x11 };
        if (getenv("R0D")) { W(0x0d, strtoul(getenv("R0D"), 0, 16)); }
        if (getenv("R07")) { W(0x07, strtoul(getenv("R07"), 0, 16)); }
        if (getenv("R0C")) { W(0x0c, strtoul(getenv("R0C"), 0, 16)); us(5000); printf("0c=%02x\n", rd(0x0c)); }
        if (getenv("ALLPWR")) { W(0x07, rd(0x07) & 0xe0); W(0x06, rd(0x06) & ~0x01); printf("pwr 06=%02x 07=%02x\n", rd(6), rd(7)); }
        for (int k = 0; k < 4; k++) {
            uint8_t sv[3] = { rd(0x0d), rd(0x0f), rd(0x11) };
            if (mm[k]) U(mm[k], 0x80, 0x80);
            R(i2s, 0x08) = 1; R(i2s, 0x04) = getenv("TXCON") ? strtoul(getenv("TXCON"), 0, 16) : 0x03000099; R(i2s, 0x00) = 0x181; R(i2s, 0x00) = 0x1a1; us(5000); R(i2s, 0x08) = 0xC;
            struct timespec a, b; long w = 0, spins = 0; clock_gettime(CLOCK_MONOTONIC, &a);
            while (w < 400 && spins < 300000) { spins++; if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) { for (int i = 0; i < 4; i++) R(i2s, 0x10) = 0; w += 4; } }
            clock_gettime(CLOCK_MONOTONIC, &b); double dt = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9;
            printf("master reg %02x (0d=%02x 0f=%02x 11=%02x): %.0f words/s\n", mm[k], rd(0x0d), rd(0x0f), rd(0x11), w / dt);
            W(0x0d, sv[0]); W(0x0f, sv[1]); W(0x11, sv[2]);
        }
        R(i2s, 0x04) = 0x03000081; return 0;
    }
    if (getenv("BSWEEP")) {   /* flip each bit of TXCON (+4) and +0x410, measure word rate */
        int offs[2] = { 0x04, 0x410 };
        for (int o = 0; o < 2; o++) for (int bit = -1; bit < 32; bit++) {
            uint32_t base = o ? 0xE8000300 : 0x03000081, v = bit < 0 ? base : base ^ (1u << bit);
            R(i2s, 0x08) = 1; R(i2s, 0x04) = 0x03000081; R(i2s, 0x410) = 0xE8000300; R(i2s, offs[o]) = v;
            R(i2s, 0x00) = 0x181; R(i2s, 0x00) = 0x1a1; us(2000); R(i2s, 0x08) = 0xC;
            struct timespec a, b; long w = 0, spins = 0; clock_gettime(CLOCK_MONOTONIC, &a);
            while (w < 400 && spins < 300000) { spins++; if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) { for (int i = 0; i < 4; i++) R(i2s, 0x10) = 0; w += 4; } }
            clock_gettime(CLOCK_MONOTONIC, &b);
            double dt = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9;
            printf("+%03x bit %2d = %08x (rd %08x): %.0f/s\n", offs[o], bit, v, R(i2s, offs[o]), w / dt);
        }
        R(i2s, 0x04) = 0x03000081; R(i2s, 0x410) = 0xE8000300; return 0;
    }
    if (getenv("CSWEEP")) {   /* drain time of 1000 words (refill at level<4) per CLKCON value */
        static const uint32_t cv[] = { 0x181, 0x1a1, 0x101, 0x121, 0x081, 0x0a1, 0x183, 0x1a3, 0x185, 0x1a5, 0x18f, 0x1af, 0x1ff, 0x3a1, 0x7a1, 0xfa1 };
        for (unsigned k = 0; k < sizeof cv / 4; k++) {
            R(i2s, 0x08) = 1; R(i2s, 0x00) = cv[k]; us(2000); R(i2s, 0x08) = 0xC;
            struct timespec a, b; long w = 0, spins = 0; clock_gettime(CLOCK_MONOTONIC, &a);
            while (w < 1000 && spins < 2000000) { spins++; if (((R(i2s, 0x3c) >> 7) & 0x1f) < 4) { for (int i = 0; i < 4; i++) R(i2s, 0x10) = 0; w += 4; } }
            clock_gettime(CLOCK_MONOTONIC, &b);
            double dt = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9;
            printf("clkcon %08x (rd %08x): %ld words in %.4f s = %.0f/s\n", cv[k], R(i2s, 0), w, dt, w / dt);
        }
        return 0;
    }
    if (getenv("RATE")) {   /* keep FIFO non-empty for 1 s, count words accepted = frame rate */
        R(i2s, 0x08) = 0xC; long w = 0; struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        for (;;) { uint32_t lv = (R(i2s, 0x3c) >> 7) & 0x1f; if (lv < 8) { R(i2s, 0x10) = 0; w++; }
            clock_gettime(CLOCK_MONOTONIC, &b); if (b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9 > 1) break; }
        printf("words/s %ld\n", w); return 0;
    }
    if (getenv("SWEEP")) {   /* which TXCOM value makes the FIFO drain? */
        for (uint32_t v = 0; v < 32; v++) {
            R(i2s, 0x08) = v; us(1000);
            for (int i = 0; i < 32; i++) R(i2s, 0x10) = 0x40004000;
            uint32_t a = R(i2s, 0x3c); us(5000); uint32_t b = R(i2s, 0x3c);
            printf("txcom %02x: st %08x -> %08x (rd %08x)\n", v, a, b, R(i2s, 8));
        }
        return 0;
    }
    if (getenv("DRAIN")) {   /* fill FIFO, then watch status (+0x3c) over time: drains = BCLK running */
        for (int k = 0; k < 4; k++) {
            for (int i = 0; i < 64; i++) R(i2s, 0x10) = 0;
            struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
            uint32_t prev = R(i2s, 0x3c); printf("filled: st %08x\n", prev);
            for (;;) { clock_gettime(CLOCK_MONOTONIC, &b); long ns = (b.tv_sec - a.tv_sec) * 1000000000L + b.tv_nsec - a.tv_nsec;
                uint32_t st = R(i2s, 0x3c); if (st != prev) { printf("  +%6ld us st %08x\n", ns / 1000, st); prev = st; }
                if (ns > 3000000) break; }
        }
        printf("clkcon %08x txcon %08x txcom %08x 410 %08x\n", R(i2s, 0), R(i2s, 4), R(i2s, 8), R(i2s, 0x410));
        return 0;
    }
    struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
    if (lk >= 0) flock(lk, LOCK_UN);                /* let i2ctool read codec status while playing */
    int flipped = 0;
    long n = 0; double ph = 0, step = 2 * M_PI * hz / 44100;
    uint32_t st0 = R(i2s, 0x3c), stmin = st0, stmax = st0;
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        double el = (t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9;
        if (el > secs) break;
        if (!flipped && el > secs / 2) { R(gpio, 0x284) = 0x213; flipped = 1; printf("spkr_mute -> 0x213 at %.1fs\n", el); fflush(stdout); }
        { static const uint8_t v6a[6] = { 0x00, 0x22, 0xa2, 0x2a, 0xaa, 0x80 };
          static int seg = -1; int sg = (int)(el / (secs / 6)); if (sg > 5) sg = 5;
          if (getenv("NO6A")) sg = seg = 0;
          if (sg != seg) { seg = sg; if (flock(lk, LOCK_EX), 1) { W(0x6a, v6a[sg]); flock(lk, LOCK_UN); }
            step = 2 * M_PI * hz * (1 + sg * 0.25) / 44100; printf("beep %d: 6a=%02x (rd %02x)\n", sg + 1, v6a[sg], rd(0x6a)); fflush(stdout); } }
        for (int g = 0; g < 64 && ((R(i2s, 0x3c) >> 7) & 0x1f) < 12; g++) {               /* pace at 44.1 kHz, ~64 frames ahead */
            int16_t s = (int16_t)(sin(ph) * 12000); ph += step;
            R(i2s, 0x10) = ((uint32_t)(uint16_t)s << 16) | (uint16_t)s; n++;
        }
        uint32_t st = R(i2s, 0x3c); if (st < stmin) stmin = st; if (st > stmax) stmax = st;
    }
    printf("wrote %ld frames; status min %08x max %08x\n", n, stmin, stmax);
    R(i2s, 0x08) = 1;
    return 0;
}
