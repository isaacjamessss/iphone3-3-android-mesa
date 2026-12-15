// SPDX-License-Identifier: GPL-2.0-only
/* t4-sparseput write|verify DEV < stream -- put a mksparse.py stream on the iPhone 4's Linux
 * partitions from iOS.  Only /dev/rdisk0s1s4 (LinuxSystem) and /dev/rdisk0s1s5 (Linux); the device
 * size must equal the image size.  verify: compare instead of writing. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define DKIOCGETBLOCKSIZE  0x40046418UL
#define DKIOCGETBLOCKCOUNT 0x40086419UL
static int rd(void *p, size_t n) { size_t g = 0; while (g < n) { ssize_t r = read(0, (char *)p + g, n - g); if (r <= 0) return -1; g += r; } return 0; }
int main(int argc, char **argv)
{
	static uint8_t buf[1 << 20], dev[1 << 20];
	uint32_t bs = 0, len; uint64_t cnt = 0, size, off, total = 0, bad = 0; char magic[4]; int fd, wr;
	if (argc != 3 || (strcmp(argv[1], "write") && strcmp(argv[1], "verify"))) { fprintf(stderr, "usage: t4-sparseput write|verify DEV < stream\n"); return 2; }
	if (strcmp(argv[2], "/dev/rdisk0s1s4") && strcmp(argv[2], "/dev/rdisk0s1s5")) { fprintf(stderr, "refused: only rdisk0s1s4/s5\n"); return 2; }
	wr = !strcmp(argv[1], "write");
	fd = open(argv[2], wr ? O_RDWR : O_RDONLY);
	if (fd < 0 || ioctl(fd, DKIOCGETBLOCKSIZE, &bs) || ioctl(fd, DKIOCGETBLOCKCOUNT, &cnt)) { perror(argv[2]); return 1; }
	if (rd(magic, 4) || memcmp(magic, "T4SP", 4) || rd(&size, 8)) { fprintf(stderr, "bad stream\n"); return 1; }
	if (size != cnt * bs) { fprintf(stderr, "refused: device %llu bytes, image %llu\n", (unsigned long long)(cnt * bs), (unsigned long long)size); return 1; }
	for (;;) {
		if (rd(&off, 8) || rd(&len, 4)) { fprintf(stderr, "truncated stream\n"); return 1; }
		if (!len) break;
		if (len > sizeof buf || off % bs || len % bs || off + len > size || rd(buf, len)) { fprintf(stderr, "bad record\n"); return 1; }
		if (wr) {
			if (pwrite(fd, buf, len, off) != (ssize_t)len) { fprintf(stderr, "write at %llu: %s\n", (unsigned long long)off, strerror(errno)); return 1; }
		} else {
			if (pread(fd, dev, len, off) != (ssize_t)len) { fprintf(stderr, "read at %llu: %s\n", (unsigned long long)off, strerror(errno)); return 1; }
			if (memcmp(dev, buf, len)) { bad++; if (bad < 10) fprintf(stderr, "DIFFERS at %llu\n", (unsigned long long)off); }
		}
		total += len;
	}
	if (wr && fsync(fd)) { perror("fsync"); return 1; }
	close(fd);
	printf("%s %s: %llu bytes, %llu differing records\n", argv[1], argv[2], (unsigned long long)total, (unsigned long long)bad);
	return bad ? 1 : 0;
}
