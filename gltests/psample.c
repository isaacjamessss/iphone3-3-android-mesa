/* psample SECONDS PID[:TID]: every 1 ms, if the thread is running read its user pc (stat field 30, kstkeip),
 * map it through /proc/PID/maps, histogram by "lib+offset" (rounded to 64 bytes); prints the top 40 and per lib */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <sys/user.h>
#include <errno.h>
struct map { unsigned long lo, hi, off; char name[96]; } maps[1024]; int nm;
struct hit { char k[128]; int n; } h[4096]; int nh, total, running;
struct lib { char name[96]; int n; } libs[128]; int nl;
static void addh(const char *k) { for (int i = 0; i < nh; i++) if (!strcmp(h[i].k, k)) { h[i].n++; return; } if (nh < 4096) { strcpy(h[nh].k, k); h[nh++].n = 1; } }
static void addl(const char *k) { for (int i = 0; i < nl; i++) if (!strcmp(libs[i].name, k)) { libs[i].n++; return; } if (nl < 128) { strcpy(libs[nl].name, k); libs[nl++].n = 1; } }
static void loadmaps(int pid) {
	char p[64]; snprintf(p, sizeof p, "/proc/%d/maps", pid); FILE *f = fopen(p, "r"); char l[512]; nm = 0;
	while (f && fgets(l, sizeof l, f) && nm < 1024) {
		unsigned long lo, hi, off; char perm[8], name[256] = ""; int n = sscanf(l, "%lx-%lx %7s %lx %*s %*s %255s", &lo, &hi, perm, &off, name);
		if (n >= 4 && perm[2] == 'x') { maps[nm].lo = lo; maps[nm].hi = hi; maps[nm].off = off; char *b = strrchr(name, '/'); strncpy(maps[nm].name, b ? b + 1 : name, 95); nm++; }
	}
	if (f) fclose(f);
}
int main(int argc, char **argv) {
	double secs = atof(argv[1]); int pid = atoi(argv[2]); char *c = strchr(argv[2], ':'); int tid = c ? atoi(c + 1) : pid;
	loadmaps(pid);
	if (ptrace(PTRACE_SEIZE, tid, 0, 0)) { perror("seize"); return 1; }
	char sp[64]; snprintf(sp, sizeof sp, "/proc/%d/task/%d/stat", pid, tid);
	struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &t); if ((t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9 > secs) break;
		char b[1024]; int fd = open(sp, O_RDONLY); if (fd < 0) break; int r = read(fd, b, sizeof b - 1); close(fd); if (r <= 0) continue; b[r] = 0;
		total++;
		char *e = strrchr(b, ')'); if (!e || e[2] != 'R') { usleep(1000); continue; }
		running++;
		/* ptrace: interrupt the running thread, read its pc, let it go */
		if (ptrace(PTRACE_INTERRUPT, tid, 0, 0)) { usleep(1000); continue; }
		int st; if (waitpid(tid, &st, __WALL) != tid) continue;
		struct user_regs regs; unsigned long pc = 0;
		if (!ptrace(PTRACE_GETREGS, tid, 0, &regs)) pc = regs.uregs[15];
		ptrace(PTRACE_CONT, tid, 0, 0);
		const char *lib = "?"; unsigned long off = pc;
		for (int i = 0; i < nm; i++) if (pc >= maps[i].lo && pc < maps[i].hi) { lib = maps[i].name; off = pc - maps[i].lo + maps[i].off; break; }
		if (pc == 0) lib = "(kernel)";
		char k[128]; snprintf(k, sizeof k, "%s+0x%lx", lib, off & ~63ul); addh(k); addl(lib);
		usleep(4000);
	}
	ptrace(PTRACE_DETACH, tid, 0, 0);
	printf("samples %d, running %d\n", total, running);
	for (int i = 0; i < nl; i++) for (int j = i + 1; j < nl; j++) if (libs[j].n > libs[i].n) { struct lib x = libs[i]; libs[i] = libs[j]; libs[j] = x; }
	for (int i = 0; i < nl && i < 8; i++) printf("LIB %5d %s\n", libs[i].n, libs[i].name);
	for (int i = 0; i < nh; i++) for (int j = i + 1; j < nh; j++) if (h[j].n > h[i].n) { struct hit x = h[i]; h[i] = h[j]; h[j] = x; }
	for (int i = 0; i < nh && i < 40; i++) printf("HOT %4d %s\n", h[i].n, h[i].k);
	return 0;
}
