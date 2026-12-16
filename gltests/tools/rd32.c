/* rd32 ADDR [COUNT]: read 32-bit words from physical memory */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
int main(int c, char **v) {
	unsigned long a = strtoul(v[1], 0, 0), n = c > 2 ? strtoul(v[2], 0, 0) : 1;
	int m = open("/dev/mem", O_RDONLY | O_SYNC);
	volatile uint32_t *p = mmap(0, 0x2000, PROT_READ, MAP_SHARED, m, a & ~0xfffUL);
	if (p == MAP_FAILED) { perror("mmap"); return 1; }
	for (unsigned long i = 0; i < n; i++) printf("%lx %08x\n", a + 4 * i, p[((a & 0xfff) >> 2) + i]);
	return 0;
}
