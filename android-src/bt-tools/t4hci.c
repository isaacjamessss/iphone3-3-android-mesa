/* t4hci (2026-12-16): talk HCI to the iPhone 4's BCM4329 Bluetooth on uart3 (0x82800000) straight through
 * /dev/mem, polled, no kernel driver. Only touches uart3's own registers and (with -r) the uart3 RTS pin's
 * GPIO config (0xBFA00100 -> 0x630 = UART function, what its tx/rx/cts pins already are).
 *   -g OFF VAL: GPIO pin reg write, -w MS: wait, -m UMCON, -q: stop before sending
 *   t4hci [-r] [-u UCON] [-b UBAUD] [-d UDIVSLOT] [HEX BYTES ...]   default: HCI_Reset 01 03 0c 00
 * Prints the uart3 registers, sends the bytes, prints whatever comes back within 500 ms. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(int c, char **v) {
	int m = open("/dev/mem", O_RDWR | O_SYNC);
	if (m < 0) { perror("/dev/mem"); return 1; }
	volatile uint32_t *u = mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0x82800000);
	volatile uint32_t *g = mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0xBFA00000);
	if (u == MAP_FAILED || g == MAP_FAILED) { perror("mmap"); return 1; }
	uint8_t tx[256]; int n = 0, i;
	for (i = 1; i < c; i++) {
		if (!strcmp(v[i], "-r")) { printf("rts pin %08x -> ", g[0x100 / 4]); g[0x100 / 4] = 0x630; printf("%08x\n", g[0x100 / 4]); }
		else if (!strcmp(v[i], "-g") && i + 2 < c) {	/* -g PINREG_OFFSET VALUE: GPIO pin config write */
			unsigned o = strtoul(v[i + 1], 0, 0), val = strtoul(v[i + 2], 0, 0); i += 2;
			printf("gpio +%03x %08x -> ", o, g[o / 4]); g[o / 4] = val; printf("%08x (UMSTAT %x)\n", g[o / 4], u[7]);
		}
		else if (!strcmp(v[i], "-w") && i + 1 < c) { usleep(1000 * strtoul(v[++i], 0, 0)); printf("waited, UMSTAT %x\n", u[7]); }
		else if (!strcmp(v[i], "-m") && i + 1 < c) u[3] = strtoul(v[++i], 0, 0);
		else if (!strcmp(v[i], "-q")) return 0;
		else if (!strcmp(v[i], "-u") && i + 1 < c) u[1] = strtoul(v[++i], 0, 0);
		else if (!strcmp(v[i], "-b") && i + 1 < c) u[0x28 / 4] = strtoul(v[++i], 0, 0);
		else if (!strcmp(v[i], "-d") && i + 1 < c) u[0x2c / 4] = strtoul(v[++i], 0, 0);
		else tx[n++] = strtoul(v[i], 0, 16);
	}
	if (!n) { tx[0] = 1; tx[1] = 3; tx[2] = 0x0c; tx[3] = 0; n = 4; }
	printf("ULCON %x UCON %x UFCON %x UMCON %x UTRSTAT %x UERSTAT %x UFSTAT %x UMSTAT %x UBAUD %x UDIVSLOT %x\n",
	       u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[10], u[11]);
	/* drain stale rx */
	for (i = 0; i < 64 && (u[6] & 0x10f); i++) (void)u[9];
	for (i = 0; i < n; i++) {
		double t0 = now();
		while (!(u[4] & 2)) if (now() - t0 > 0.1) { printf("tx stuck (UTRSTAT %x UMSTAT %x)\n", u[4], u[7]); return 2; }
		u[8] = tx[i];
	}
	printf("sent %d bytes; rx:", n);
	double t0 = now(); int got = 0;
	while (now() - t0 < 0.5) {
		if (u[6] & 0x10f) { printf(" %02x", u[9] & 0xff); got++; t0 = now() - 0.4; }
	}
	printf("%s\nUTRSTAT %x UERSTAT %x UFSTAT %x UMSTAT %x\n", got ? "" : " (nothing)", u[4], u[5], u[6], u[7]);
	return 0;
}
