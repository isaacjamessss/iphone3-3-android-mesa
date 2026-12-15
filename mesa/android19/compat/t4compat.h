/* t4compat.h: bionic API 22 (Android 5.1) gaps for Mesa 26 (force-included via -include). 2026-12-12 */
#ifndef T4COMPAT_H
#define T4COMPAT_H
#if defined(__ANDROID__) && __ANDROID_API__ < 26
#include <stdio.h>
#include <pthread.h>
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#if __ANDROID_API__ < 23
FILE *t4_open_memstream(char **ptr, size_t *size) __attribute__((visibility("hidden")));
#define open_memstream t4_open_memstream
#endif
#if __ANDROID_API__ < 24
typedef struct { pthread_mutex_t m; pthread_cond_t c; unsigned count, waiting, phase; } t4_barrier_t;
#define pthread_barrier_t t4_barrier_t
#define pthread_barrierattr_t int
#define PTHREAD_BARRIER_SERIAL_THREAD (-1)
int t4_barrier_init(t4_barrier_t *b, const int *a, unsigned count) __attribute__((visibility("hidden")));
int t4_barrier_destroy(t4_barrier_t *b) __attribute__((visibility("hidden")));
int t4_barrier_wait(t4_barrier_t *b) __attribute__((visibility("hidden")));
#define pthread_barrier_init t4_barrier_init
#define pthread_barrier_destroy t4_barrier_destroy
#define pthread_barrier_wait t4_barrier_wait
#endif
#if __ANDROID_API__ < 21	/* KitKat (API 19) */
#include <time.h>
int t4_condattr_setclock(pthread_condattr_t *a, clockid_t c) __attribute__((visibility("hidden")));
int t4_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abs) __attribute__((visibility("hidden")));
int t4_inotify_init1(int flags) __attribute__((visibility("hidden")));
const char *t4_getprogname(void) __attribute__((visibility("hidden")));
#define pthread_condattr_setclock t4_condattr_setclock
#define pthread_mutex_timedlock t4_mutex_timedlock
#define inotify_init1 t4_inotify_init1
#define getprogname t4_getprogname
char *t4_stpcpy(char *d, const char *s) __attribute__((visibility("hidden")));
#define stpcpy t4_stpcpy
#endif
/* SysV shm: only the sw winsys (drisw) uses it; we never take that path */
int t4_shmget(int k, size_t s, int f) __attribute__((visibility("hidden")));
void *t4_shmat(int id, const void *a, int f) __attribute__((visibility("hidden")));
int t4_shmdt(const void *a) __attribute__((visibility("hidden")));
int t4_shmctl(int id, int cmd, void *buf) __attribute__((visibility("hidden")));
#define shmget t4_shmget
#define shmat t4_shmat
#define shmdt t4_shmdt
#define shmctl(i, c, b) t4_shmctl(i, c, (void *)(b))
#ifndef IPC_PRIVATE
#define IPC_PRIVATE 0
#define IPC_CREAT 01000
#define IPC_RMID 0
#endif
#ifdef __cplusplus
}
#endif
#endif
#endif
