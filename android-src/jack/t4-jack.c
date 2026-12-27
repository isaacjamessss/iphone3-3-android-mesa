/* t4-jack: headphone detection for the iPhone 4 (n92). The headset chip CD3282 "Mikey" (I2C0 0x39) is set up like
 * AppleCD3282Mikey does (iOS 5.1.1 disassembly; without the setup its registers never move), then register 0x0c bit 3 =
 * plugged (2026-12-23, verified in/out). Two equal polls = a change: "hp"/"spk" into the route FIFO, and SW_HEADPHONE_INSERT
 * on a uinput device for Android (WiredAccessoryManager: pauses music on unplug, own volume).
 * t4-jack [-v]: -v prints instead of being quiet. I2C0 is shared with the PMU and the codec: flock /dev/.pmutool.lock. */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#define POLL_US 250000
static volatile uint32_t *i2c; static int lk;
#define R(o) i2c[(o) / 4]
static int xfer(int w, uint8_t reg, uint8_t *b)
{
	uint32_t st = 0;
	if (flock(lk, LOCK_EX)) return -1;
	R(0x0C) = R(0x0C); R(0x00) = 0x39; R(0x14) = 0; R(0x10) = reg; R(0x18) = 1;
	if (w) R(0x20) = *b;
	R(0x24) = (w ? 1 : 0) | 4;
	for (int t = 0; t < 400 && !(st = R(0x0C)); t++) usleep(100);
	int bad = !st || (st & 0x20);
	if (!bad && !w) *b = R(0x20);
	R(0x0C) = st;
	flock(lk, LOCK_UN);
	return bad ? -1 : 0;
}
static int W(uint8_t r, uint8_t v) { return xfer(1, r, &v); }
static int rd(uint8_t r) { uint8_t v = 0; return xfer(0, r, &v) ? -1 : v; }
static void setup(void)
{
	W(1, 0x80); usleep(5000); W(4, 0x21); W(1, 0x34);	/* reset, detector select */
	W(2, 0x40); W(3, 0x72); W(0, 0x01);			/* mode 0, headset-sense 2 (device tree) */
	usleep(10000); W(9, 0xfc); W(8, 0xff);			/* plug events only */
	usleep(300000);
}
static void route(const char *s)
{
	int f = open("/dev/t4-audio-ctl", O_WRONLY | O_NONBLOCK);
	if (f < 0) return;
	if (write(f, s, strlen(s)) < 0) perror("route");
	close(f);
}
static void sw(int u, int in)
{
	struct input_event e[2];
	if (u < 0) return;
	memset(e, 0, sizeof e);
	e[0].type = EV_SW; e[0].code = SW_HEADPHONE_INSERT; e[0].value = in; e[1].type = EV_SYN;
	if (write(u, e, sizeof e) < 0) perror("uinput");
}
int main(int c, char **v)
{
	int verbose = c > 1 && !strcmp(v[1], "-v"), mem = open("/dev/mem", O_RDWR | O_SYNC), state = -1, last = -1, ticks = 0;
	lk = open("/dev/.pmutool.lock", O_CREAT | O_RDWR, 0666);
	i2c = (volatile uint32_t *)syscall(__NR_mmap2, 0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0x83200000UL >> 12);
	if (mem < 0 || lk < 0 || (unsigned long)i2c > 0xfffff000UL) { perror("i2c"); return 1; }
	int u = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (u >= 0) {
		struct uinput_user_dev d;
		memset(&d, 0, sizeof d); strcpy(d.name, "t4-jack"); d.id.bustype = BUS_HOST; d.id.vendor = 0x05ac; d.id.product = 0x3282;
		ioctl(u, UI_SET_EVBIT, EV_SW); ioctl(u, UI_SET_SWBIT, SW_HEADPHONE_INSERT);
		if (write(u, &d, sizeof d) != sizeof d || ioctl(u, UI_DEV_CREATE)) { perror("uinput"); close(u); u = -1; }
	}
	setup();
	for (;; usleep(POLL_US), ticks++) {
		int r = rd(0x0c), in;
		if (r < 0) continue;
		if (ticks % 40 == 39 && rd(1) != 0x34) { setup(); last = -1; continue; }	/* somebody reset the chip */
		in = !!(r & 8);
		if (in == last && in != state) {
			if (state >= 0 || in) route(in ? "hp\n" : "spk\n");
			sw(u, in); state = in;
			if (verbose) { printf("%s (0c=%02x)\n", in ? "PLUGGED IN" : "unplugged", r); fflush(stdout); }
			int k = open("/dev/kmsg", O_WRONLY);
			if (k >= 0) { const char *m = in ? "t4-jack: headphones\n" : "t4-jack: speaker\n"; if (write(k, m, strlen(m)) < 0) {} close(k); }
		}
		last = in;
	}
}
