/* wsample SECONDS PID[:TID] ...: every 2 ms read each thread's state + wchan, print a histogram */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define MAXK 256
static char key[MAXK][96]; static int cnt[MAXK], nk;
static void add(const char *k) { for (int i = 0; i < nk; i++) if (!strcmp(key[i], k)) { cnt[i]++; return; } if (nk < MAXK) { strncpy(key[nk], k, 95); cnt[nk++] = 1; } }
static int rd(const char *p, char *b, int n) { int f = open(p, O_RDONLY); if (f < 0) return -1; int r = read(f, b, n - 1); close(f); if (r < 0) r = 0; b[r] = 0; return r; }
int main(int argc, char **argv) {
	double secs = atof(argv[1]); struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &t); if ((t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9 > secs) break;
		for (int a = 2; a < argc; a++) {
			char p[96], st[512], wc[96], k[96]; int pid = atoi(argv[a]); char *c = strchr(argv[a], ':'); int tid = c ? atoi(c + 1) : pid;
			snprintf(p, sizeof p, "/proc/%d/task/%d/stat", pid, tid); if (rd(p, st, sizeof st) <= 0) continue;
			char *e = strrchr(st, ')'); char s = e ? e[2] : '?';
			snprintf(p, sizeof p, "/proc/%d/task/%d/wchan", pid, tid); if (rd(p, wc, sizeof wc) < 0) strcpy(wc, "?");
			snprintf(k, sizeof k, "%s %c %s", argv[a], s, s == 'R' ? "-" : wc); add(k);
		}
		usleep(2000);
	}
	for (int i = 0; i < nk; i++) for (int j = i + 1; j < nk; j++) if (cnt[j] > cnt[i]) { int x = cnt[i]; cnt[i] = cnt[j]; cnt[j] = x; char tk[96]; strcpy(tk, key[i]); strcpy(key[i], key[j]); strcpy(key[j], tk); }
	for (int i = 0; i < nk && i < 18; i++) printf("%5d %s\n", cnt[i], key[i]);
	return 0;
}
