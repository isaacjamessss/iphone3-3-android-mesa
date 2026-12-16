/* scanpeek: dump the buffer the CLCD scans (addr reg 0x89004044), 640x960 xRGB, to argv[1] */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
int main(int c, char **v) {
	int m = open("/dev/mem", O_RDWR | O_SYNC); if (m < 0) { perror("mem"); return 1; }
	volatile uint32_t *r = mmap(0, 4096, PROT_READ, MAP_SHARED, m, 0x89004000);
	if (r == MAP_FAILED) { perror("reg"); return 1; }
	uint32_t a = r[0x44 / 4]; size_t n = 640 * 960 * 4;
	printf("scanout 0x%08x\n", a);
	uint8_t *p = mmap(0, n, PROT_READ, MAP_SHARED, m, a & ~0xfffu);
	if (p == MAP_FAILED) { perror("fb"); return 1; }
	FILE *o = fopen(c > 1 ? v[1] : "/data/local/tmp/scan.raw", "wb"); fwrite(p + (a & 0xfff), 1, n, o); fclose(o);
	return 0;
}
