// t4-ntp HOST...: one SNTP query per host until one answers sanely, then settimeofday(). Exit 0 = clock set.
#include <netdb.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
int main(int c, char **v)
{
	for (int i = 1; i < c; i++) {
		struct addrinfo h = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *a;
		if (getaddrinfo(v[i], "123", &h, &a)) continue;
		int s = socket(AF_INET, SOCK_DGRAM, 0);
		struct timeval to = { 4, 0 };
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to);
		uint32_t q[12] = { htonl(0x23000000) }, r[12]; struct timespec t0, t1, ck;
		clock_gettime(CLOCK_MONOTONIC, &t0); q[10] = htonl(t0.tv_nsec ^ getpid()); q[11] = htonl(t0.tv_sec);	// echoed back: our answer
		int ok = !connect(s, a->ai_addr, a->ai_addrlen) && send(s, q, 48, 0) == 48 && recv(s, r, 48, 0) == 48;
		clock_gettime(CLOCK_MONOTONIC, &t1); freeaddrinfo(a); close(s);
		uint32_t w = ntohl(r[0]), stratum = w >> 16 & 255;
		if (!ok || (w >> 24 & 7) != 4 || !stratum || stratum > 15 || r[6] != q[10] || r[7] != q[11]) continue;
		// server transmit time + half the round trip
		double t = (double)(ntohl(r[10]) - 2208988800u) + ntohl(r[11]) / 4294967296.0 + ((t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9) / 2;
		if (t < 1790000000) continue;
		struct timeval n = { (time_t)t, (suseconds_t)((t - (time_t)t) * 1e6) };
		if (settimeofday(&n, 0)) { perror("settimeofday"); return 2; }
		printf("%s\n", v[i]); return 0;
	}
	return 1;
}
