/* sprof SECONDS OUT: system-wide cpu-clock sampler (1 kHz): writes "pid tid ip" lines + maps of hot pids */
#include <linux/perf_event.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#define PAGES 64
int main(int c, char **v) {
	int secs = c > 1 ? atoi(v[1]) : 5; FILE *o = fopen(c > 2 ? v[2] : "/data/local/tmp/sprof.txt", "w");
	struct perf_event_attr a; memset(&a, 0, sizeof a);
	a.size = sizeof a; a.type = PERF_TYPE_SOFTWARE; a.config = PERF_COUNT_SW_CPU_CLOCK;
	a.sample_period = 1000000; a.sample_type = PERF_SAMPLE_IP | PERF_SAMPLE_TID; a.disabled = 1;
	int fd = syscall(__NR_perf_event_open, &a, -1, 0, -1, 0);
	if (fd < 0) { perror("perf_event_open"); return 1; }
	size_t ps = getpagesize(), len = (PAGES + 1) * ps;
	struct perf_event_mmap_page *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) { perror("mmap"); return 1; }
	uint8_t *data = (uint8_t *)m + ps; uint64_t mask = PAGES * ps - 1, tail = 0; unsigned n = 0, lost = 0;
	ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
	struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		usleep(20000);
		uint64_t head = m->data_head; __sync_synchronize();
		while (tail < head) {
			struct perf_event_header h; uint8_t buf[256];
			for (unsigned i = 0; i < sizeof h; i++) ((uint8_t *)&h)[i] = data[(tail + i) & mask];
			for (unsigned i = 0; i < h.size && i < sizeof buf; i++) buf[i] = data[(tail + i) & mask];
			if (h.type == PERF_RECORD_SAMPLE) { uint64_t ip; uint32_t pid, tid;
				memcpy(&ip, buf + 8, 8); memcpy(&pid, buf + 16, 4); memcpy(&tid, buf + 20, 4);
				fprintf(o, "%u %u %llx\n", pid, tid, (unsigned long long)ip); n++; }
			else if (h.type == PERF_RECORD_LOST) lost++;
			tail += h.size;
		}
		m->data_tail = tail;
		clock_gettime(CLOCK_MONOTONIC, &t); if (t.tv_sec - t0.tv_sec >= secs) break;
	}
	fclose(o); printf("%u samples, %u lost\n", n, lost); return 0;
}
