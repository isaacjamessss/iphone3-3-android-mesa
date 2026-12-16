/* gemlist PID FD [MAXH]: list the GEM handles of another process's DRM file (pidfd_getfd + PRIME export):
 * handle, size, exporter (fdinfo exp_name). Read-only apart from the dma-buf fds it opens and closes. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
struct drm_prime_handle { uint32_t handle, flags; int32_t fd; };
#define DRM_IOCTL_PRIME_HANDLE_TO_FD _IOWR('d', 0x2d, struct drm_prime_handle)
int main(int c, char **v) {
	if (c < 3) { fprintf(stderr, "gemlist PID FD [MAXH]\n"); return 1; }
	int pid = atoi(v[1]), sfd = atoi(v[2]), maxh = c > 3 ? atoi(v[3]) : 4096;
	int pf = syscall(434, pid, 0); if (pf < 0) { perror("pidfd_open"); return 1; }
	int f = syscall(438, pf, sfd, 0); if (f < 0) { perror("pidfd_getfd"); return 1; }
	unsigned n = 0; unsigned long long tot = 0, by[8] = {0}; char names[8][32] = {{0}}; int nn = 0;
	for (int h = 1; h <= maxh; h++) {
		struct drm_prime_handle p = { (uint32_t)h, O_CLOEXEC, -1 };
		if (ioctl(f, DRM_IOCTL_PRIME_HANDLE_TO_FD, &p)) continue;
		off_t sz = lseek(p.fd, 0, SEEK_END);
		char path[64], line[128], exp[32] = "?"; snprintf(path, sizeof path, "/proc/self/fdinfo/%d", p.fd);
		FILE *fi = fopen(path, "r");
		while (fi && fgets(line, sizeof line, fi)) if (!strncmp(line, "exp_name:", 9)) sscanf(line + 9, "%31s", exp);
		if (fi) fclose(fi);
		close(p.fd);
		printf("h %4d  %8lld KiB  %s\n", h, (long long)sz >> 10, exp);
		n++; tot += sz;
		int k; for (k = 0; k < nn && strcmp(names[k], exp); k++); if (k == nn && nn < 8) strcpy(names[nn++], exp);
		if (k < 8) by[k] += sz;
	}
	printf("%u handles, %llu KiB\n", n, tot >> 10);
	for (int k = 0; k < nn; k++) printf("  %s: %llu KiB\n", names[k], by[k] >> 10);
	return 0;
}
