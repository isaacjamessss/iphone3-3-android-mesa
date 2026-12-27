/* mikeytest: iPhone 4 headset chip CD3282 "Mikey" (I2C0 0x39) set up like AppleCD3282Mikey (iOS 5.1.1 disassembly):
 * reset reg1=0x80, reg4=0x21; config(mode): reg2, reg3 (0x62|sense<<3 or 0x66|..), reg0, 10 ms, reg2; masks reg9=~ba reg8=~bb.
 * Prints regs 0x00-0x0f and the 3-byte burst 0x8a for each of the 10 modes x reg1 selections. Run once unplugged, once plugged. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
static volatile uint32_t *i2c; static int lk, errs;
#define R(o) i2c[(o) / 4]
static int xfer(int w, uint8_t reg, uint8_t *b, int n)
{
	uint32_t st = 0;
	flock(lk, LOCK_EX);
	R(0x0C) = R(0x0C); R(0x00) = 0x39; R(0x14) = 0; R(0x10) = reg; R(0x18) = n;
	if (w) for (int i = 0; i < n; i++) R(0x20) = b[i];
	R(0x24) = (w ? 1 : 0) | 4;
	for (int t = 0; t < 2000 && !(st = R(0x0C)); t++) usleep(50);
	int bad = !st || (st & 0x20);
	if (!bad && !w) for (int i = 0; i < n; i++) b[i] = R(0x20);
	R(0x0C) = st;
	flock(lk, LOCK_UN);
	errs += bad; return bad ? -1 : 0;
}
static void W(uint8_t r, uint8_t v) { xfer(1, r, &v, 1); }
static int rd(uint8_t r) { uint8_t v = 0; return xfer(0, r, &v, 1) ? -1 : v; }
int main(void)
{
	static const struct { uint8_t r0, r2, hi, ba, bb; } m[10] = {	/* hi: reg3 = 0x66 (1) or 0x62 (0), | headset-sense 2 << 3 */
		{ 0x01, 0x40, 0, 0x00, 0x00 }, { 0x01, 0x40, 0, 0x00, 0x00 }, { 0x42, 0x40, 0, 0x00, 0xc0 }, { 0x25, 0x40, 0, 0x00, 0x00 },
		{ 0x32, 0x40, 1, 0x00, 0x00 }, { 0x23, 0x46, 1, 0x04, 0x80 }, { 0x37, 0x46, 1, 0xc4, 0xc0 }, { 0x33, 0x40, 1, 0x80, 0x40 },
		{ 0x3f, 0x46, 1, 0xc4, 0xdf }, { 0xbf, 0x40, 1, 0x18, 0x00 } };
	static const uint8_t sel[2] = { 0x00, 0x34 };
	int mem = open("/dev/mem", O_RDWR | O_SYNC); lk = open("/dev/.pmutool.lock", O_CREAT | O_RDWR, 0666);
	i2c = (volatile uint32_t *)syscall(__NR_mmap2, 0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0x83200000UL >> 12);
	if (mem < 0 || (unsigned long)i2c > 0xfffff000UL) { perror("mem"); return 1; }
	printf("as found:"); for (int r = 0; r < 16; r++) printf(" %02x", rd(r) & 0xff); printf("\n");
	if (errs > 4) { printf("chip does not answer\n"); return 1; }
	for (int s = 0; s < 2; s++) for (int k = 0; k < 10; k++) {
		W(1, 0x80); usleep(5000); W(4, 0x21); W(1, sel[s]);
		uint8_t r2 = m[k].r2; if (rd(7) == 1) r2 &= 0x42;
		if (!(r2 & 2)) W(2, r2);
		W(3, (m[k].hi ? 0x66 : 0x62) | 2 << 3); W(0, m[k].r0); usleep(10000); if (r2 & 2) W(2, r2);
		W(9, (uint8_t)~(m[k].ba | 3)); W(8, (uint8_t)~m[k].bb); usleep(150000);
		uint8_t b[3] = { 0 }; xfer(0, 0x8a, b, 3);
		printf("m%d s%02x:", k, sel[s]); for (int r = 0; r < 16; r++) printf(" %02x", rd(r) & 0xff); printf(" | %02x %02x %02x\n", b[0], b[1], b[2]);
	}
	W(1, 0x80); usleep(5000); W(4, 0x21); printf("i2c errors %d\n", errs); return 0;
}
