/*
 * t4-buttons: iPhone 4 (n92) Home / Power / Volume keys -> Linux uinput, for Android on the mainline kernel
 * (which has no key driver). Pins measured 2026-12-13 with gpiocap: A4 GPIO pin config words at physical
 * 0xBFA00000 + 4*pin, bit 0 = level, buttons active LOW:
 *   GPIO0 Home, GPIO1 Power (hold), GPIO2 Volume up, GPIO3 Volume down, GPIO4 ringer switch (0/1).
 * Polls every 20 ms (one 32-bit read per pin, ~nothing). Ringer switch (useless on Android): every flip, either
 * direction, = one BACK press (KEY_BACK), after 3 stable polls (60 ms debounce). 2026-12-14.
 * Home like iOS (2026-12-23): two quick presses = recent apps (KEY 580, APP_SWITCH) without going home first, so a single
 * press is reported DOUBLE_MS after its release; held HOLD_MS = a real long press.
 */
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static const struct { int pin, key; } keys[] = {
	{ 0, KEY_HOMEPAGE }	/* Generic.kl: 172 = HOME (102 KEY_HOME = MOVE_HOME) */, { 1, KEY_POWER }, { 2, KEY_VOLUMEUP }, { 3, KEY_VOLUMEDOWN },
};
#define NKEYS (int)(sizeof(keys) / sizeof(keys[0]))

#define KEY_RECENTS	580	/* KEY_APPSELECT; Generic.kl: APP_SWITCH */
#define DOUBLE_MS	250
#define HOLD_MS		400

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

static void emit(int fd, int type, int code, int val)
{
	struct input_event ev;
	memset(&ev, 0, sizeof ev);
	ev.type = type; ev.code = code; ev.value = val;
	if (write(fd, &ev, sizeof ev) < 0)
		perror("write");
}

/* edge: the level just changed. Returns nothing; sends its own SYNs */
static void home(int fd, int edge, int d)
{
	static enum { IDLE, FIRST, GAP, SECOND, HOLD } st;
	static long t;
	long n = now_ms();

	if (edge && d) {
		if (st == GAP) { st = SECOND; emit(fd, EV_KEY, KEY_RECENTS, 1); }
		else { st = FIRST; t = n; return; }
	} else if (edge) {
		if (st == FIRST) { st = GAP; t = n; return; }
		if (st != SECOND && st != HOLD) return;
		emit(fd, EV_KEY, st == SECOND ? KEY_RECENTS : KEY_HOMEPAGE, 0);
		st = IDLE;
	} else if (st == FIRST && n - t >= HOLD_MS) {
		st = HOLD;
		emit(fd, EV_KEY, KEY_HOMEPAGE, 1);
	} else if (st == GAP && n - t >= DOUBLE_MS) {
		st = IDLE;
		emit(fd, EV_KEY, KEY_HOMEPAGE, 1);
		emit(fd, EV_SYN, SYN_REPORT, 0);
		emit(fd, EV_KEY, KEY_HOMEPAGE, 0);
	} else
		return;
	emit(fd, EV_SYN, SYN_REPORT, 0);
}

int main(void)
{
	int mem = open("/dev/mem", O_RDONLY | O_SYNC);
	if (mem < 0) { perror("/dev/mem"); return 1; }
	volatile uint32_t *g = (volatile uint32_t *)syscall(__NR_mmap2, 0, 4096, PROT_READ, MAP_SHARED, mem, 0xBFA00000UL >> 12);
	if ((unsigned long)g > 0xfffff000UL) { perror("mmap2"); return 1; }

	int u = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (u < 0) u = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
	if (u < 0) { perror("uinput"); return 1; }
	ioctl(u, UI_SET_EVBIT, EV_KEY);
	for (int i = 0; i < NKEYS; i++)
		ioctl(u, UI_SET_KEYBIT, keys[i].key);
	ioctl(u, UI_SET_KEYBIT, KEY_BACK);
	ioctl(u, UI_SET_KEYBIT, KEY_RECENTS);
	struct uinput_user_dev dev;
	memset(&dev, 0, sizeof dev);
	strcpy(dev.name, "t4-buttons");
	dev.id.bustype = BUS_HOST; dev.id.vendor = 0x05ac; dev.id.product = 0x1297; dev.id.version = 1;
	if (write(u, &dev, sizeof dev) != sizeof dev || ioctl(u, UI_DEV_CREATE)) { perror("UI_DEV_CREATE"); return 1; }

	int down[NKEYS] = { 0 };
	int ring = g[4] & 1, ring_new = ring, ring_n = 0;	/* ringer: current level, candidate, stable polls */
	for (;;) {
		int any = 0;
		for (int i = 0; i < NKEYS; i++) {
			int d = !(g[keys[i].pin] & 1);
			if (keys[i].key == KEY_HOMEPAGE) {
				home(u, d != down[i], d);
				down[i] = d;
			} else if (d != down[i]) {
				down[i] = d;
				emit(u, EV_KEY, keys[i].key, d);
				any = 1;
			}
		}
		int r = g[4] & 1;
		if (r != ring) {
			if (r == ring_new)
				ring_n++;
			else {
				ring_new = r;
				ring_n = 1;
			}
			if (ring_n >= 3) {	/* flipped and stayed: one BACK press */
				ring = r;
				ring_n = 0;
				emit(u, EV_KEY, KEY_BACK, 1);
				emit(u, EV_SYN, SYN_REPORT, 0);
				emit(u, EV_KEY, KEY_BACK, 0);
				any = 1;
			}
		} else {
			ring_new = r;
			ring_n = 0;
		}
		if (any)
			emit(u, EV_SYN, SYN_REPORT, 0);
		usleep(20000);
	}
}
