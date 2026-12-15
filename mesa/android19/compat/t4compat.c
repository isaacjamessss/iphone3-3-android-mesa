#define _BSD_SOURCE 1
#define _DEFAULT_SOURCE 1
/* t4compat.c: implementations for t4compat.h (bionic API 22). */
#include "t4compat.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if __ANDROID_API__ < 23
struct ms { char **ptr; size_t *size; char *buf; size_t len, cap, pos; };
static int ms_grow(struct ms *m, size_t need)
{
	if (need + 1 <= m->cap) return 0;
	size_t c = m->cap ? m->cap : 256;
	while (c < need + 1) c *= 2;
	char *n = realloc(m->buf, c);
	if (!n) return -1;
	memset(n + m->cap, 0, c - m->cap);
	m->buf = n; m->cap = c;
	return 0;
}
static int ms_write(void *c, const char *b, int n)
{
	struct ms *m = c;
	if (ms_grow(m, m->pos + n)) { errno = ENOMEM; return -1; }
	memcpy(m->buf + m->pos, b, n);
	m->pos += n;
	if (m->pos > m->len) m->len = m->pos;
	m->buf[m->len] = 0;
	*m->ptr = m->buf; *m->size = m->len;
	return n;
}
static fpos_t ms_seek(void *c, fpos_t off, int wh)
{
	struct ms *m = c;
	long p = wh == SEEK_SET ? off : wh == SEEK_CUR ? (long)m->pos + off : (long)m->len + off;
	if (p < 0) { errno = EINVAL; return -1; }
	if (ms_grow(m, p)) { errno = ENOMEM; return -1; }
	m->pos = p;
	return p;
}
static int ms_close(void *c)
{
	struct ms *m = c;
	*m->ptr = m->buf; *m->size = m->len;
	free(m);
	return 0;
}
FILE *t4_open_memstream(char **ptr, size_t *size)
{
	struct ms *m = calloc(1, sizeof(*m));
	if (!m) return NULL;
	m->ptr = ptr; m->size = size;
	if (ms_grow(m, 0)) { free(m); return NULL; }
	*ptr = m->buf; *size = 0;
	return funopen(m, NULL, ms_write, ms_seek, ms_close);
}
#endif

#if __ANDROID_API__ < 24
int t4_barrier_init(t4_barrier_t *b, const int *a, unsigned count)
{
	(void)a;
	if (!count) return EINVAL;
	pthread_mutex_init(&b->m, NULL); pthread_cond_init(&b->c, NULL);
	b->count = count; b->waiting = 0; b->phase = 0;
	return 0;
}
int t4_barrier_destroy(t4_barrier_t *b)
{
	pthread_cond_destroy(&b->c); pthread_mutex_destroy(&b->m);
	return 0;
}
int t4_barrier_wait(t4_barrier_t *b)
{
	pthread_mutex_lock(&b->m);
	unsigned phase = b->phase;
	if (++b->waiting == b->count) {
		b->waiting = 0; b->phase++;
		pthread_cond_broadcast(&b->c);
		pthread_mutex_unlock(&b->m);
		return PTHREAD_BARRIER_SERIAL_THREAD;
	}
	while (phase == b->phase) pthread_cond_wait(&b->c, &b->m);
	pthread_mutex_unlock(&b->m);
	return 0;
}
#endif

int t4_shmget(int k, size_t s, int f) { (void)k; (void)s; (void)f; errno = ENOSYS; return -1; }
void *t4_shmat(int id, const void *a, int f) { (void)id; (void)a; (void)f; errno = ENOSYS; return (void *)-1; }
int t4_shmdt(const void *a) { (void)a; errno = ENOSYS; return -1; }
int t4_shmctl(int id, int cmd, void *buf) { (void)id; (void)cmd; (void)buf; errno = ENOSYS; return -1; }

#if __ANDROID_API__ < 21
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
/* bionic 19 condvars always time out against CLOCK_REALTIME: accept the request, keep the default */
int t4_condattr_setclock(pthread_condattr_t *a, clockid_t c) { (void)a; (void)c; return 0; }
int t4_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abs)
{
	for (;;) {
		struct timespec now, d = { 0, 1000000 };
		if (!pthread_mutex_trylock(m))
			return 0;
		clock_gettime(CLOCK_REALTIME, &now);
		if (now.tv_sec > abs->tv_sec || (now.tv_sec == abs->tv_sec && now.tv_nsec >= abs->tv_nsec))
			return ETIMEDOUT;
		nanosleep(&d, NULL);
	}
}
char *t4_stpcpy(char *d, const char *s) { size_t n = strlen(s); memcpy(d, s, n + 1); return d + n; }
int t4_inotify_init1(int flags) { return syscall(__NR_inotify_init1, flags); }
const char *t4_getprogname(void)
{
	static char name[64];
	if (!name[0]) {
		int fd = open("/proc/self/cmdline", O_RDONLY);
		if (fd >= 0) {
			int n = read(fd, name, sizeof(name) - 1);
			close(fd);
			if (n > 0) name[n] = 0;
		}
		char *s = strrchr(name, '/');
		if (s) memmove(name, s + 1, strlen(s));
	}
	return name;
}
#endif
#if __ANDROID_API__ < 21
/* clang turns strcpy+strlen into stpcpy calls itself: give the link a real one (bionic has it from 21) */
#undef stpcpy
__attribute__((visibility("hidden"))) char *stpcpy(char *d, const char *s) { return t4_stpcpy(d, s); }
#endif
