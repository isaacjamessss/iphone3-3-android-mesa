/* bttty TTY BAUD HEXBYTES...: raw 8N1 + RTS/CTS, write the bytes, print the reply (300 ms quiet = done) */
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>
static speed_t sp(long b) { switch (b) { case 115200: return B115200; case 921600: return B921600;
	case 1500000: return B1500000; case 2000000: return B2000000; case 3000000: return B3000000; } return B115200; }
int main(int c, char **v) {
	int fd = open(v[1], O_RDWR | O_NOCTTY); if (fd < 0) { perror(v[1]); return 1; }
	struct termios t; tcgetattr(fd, &t); cfmakeraw(&t); t.c_cflag |= CRTSCTS | CLOCAL | CREAD;
	cfsetspeed(&t, sp(atol(v[2]))); tcsetattr(fd, TCSANOW, &t); tcflush(fd, TCIOFLUSH);
	unsigned char b[300]; int n = 0; for (int i = 3; i < c; i++) b[n++] = strtoul(v[i], 0, 16);
	if (write(fd, b, n) != n) perror("write");
	printf("rx:"); struct pollfd p = { fd, POLLIN, 0 }; int got = 0;
	while (poll(&p, 1, 300) > 0) { int k = read(fd, b, sizeof b); for (int i = 0; i < k; i++) printf(" %02x", b[i]); got += k; }
	printf("%s\n", got ? "" : " (nothing)"); return 0;
}
