/* devsize -- print a disk device's size in bytes (iOS: DKIOCGETBLOCKSIZE x DKIOCGETBLOCKCOUNT).
 * Usage: devsize /dev/rdisk0s1s5
 * The prebuilt ./devsize does exactly this (open, two ioctls, printf "%llu"). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/disk.h>

int main(int argc, char **argv)
{
	uint32_t bs = 0;
	uint64_t n = 0;
	int fd;

	if (argc != 2) {
		fprintf(stderr, "usage: devsize DEV\n");
		return 2;
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0 || ioctl(fd, DKIOCGETBLOCKSIZE, &bs) || ioctl(fd, DKIOCGETBLOCKCOUNT, &n)) {
		perror(argv[1]);
		return 1;
	}
	printf("%llu\n", (unsigned long long)bs * n);
	return 0;
}
