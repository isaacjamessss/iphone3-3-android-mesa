/* bufpeek PID: for each 640x960x4 dma-buf the process holds, print the bounding box of non-black pixels */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
int main(int c, char **v) {
	int pid = atoi(v[1]), pf = syscall(434 /* pidfd_open */, pid, 0);
	if (pf < 0) { perror("pidfd_open"); return 1; }
	for (int fd = 0; fd < 1024; fd++) {
		char p[64], l[128] = { 0 }; snprintf(p, sizeof p, "/proc/%d/fd/%d", pid, fd);
		if (readlink(p, l, sizeof l - 1) < 0 || !strstr(l, "dmabuf")) continue;
		int f = syscall(438 /* pidfd_getfd */, pf, fd, 0); if (f < 0) continue;
		off_t n = lseek(f, 0, SEEK_END); if (n < 640 * 960 * 4) { close(f); continue; }
		uint8_t *m = mmap(0, n, PROT_READ, MAP_SHARED, f, 0); if (m == MAP_FAILED) { close(f); continue; }
		int x0 = 9999, y0 = 9999, x1 = -1, y1 = -1;
		for (int y = 0; y < 960; y++) for (int x = 0; x < 640; x++) { uint8_t *q = m + (y * 640 + x) * 4; if (q[0] > 40 || q[1] > 40 || q[2] > 40) { if (x < x0) x0 = x; if (y < y0) y0 = y; if (x > x1) x1 = x; if (y > y1) y1 = y; } }
		printf("fd %d size %ld: content x %d..%d y %d..%d\n", fd, (long)n, x0, x1, y0, y1);
		munmap(m, n); close(f);
	}
	return 0;
}
