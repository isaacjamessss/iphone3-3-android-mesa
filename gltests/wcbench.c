/* wcbench: CPU read bandwidth from a powervr_sgx BO mapping (write-combined) into fb0, by copy method.
 * No GPU job is submitted: only CREATE_BO + GET_BO_MMAP_OFFSET + mmap. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <arm_neon.h>
#include "drm.h"
#include "powervr_sgx_drm.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static void cp_neon(void *d, const void *s, size_t n)
{
	uint8_t *dd = d; const uint8_t *ss = s;
	for (size_t i = 0; i < n; i += 64) {
		uint8x16x4_t v = vld1q_u8_x4(ss + i);
		vst1q_u8_x4(dd + i, v);
	}
}

static void cp_neon_pld(void *d, const void *s, size_t n)
{
	uint8_t *dd = d; const uint8_t *ss = s;
	for (size_t i = 0; i < n; i += 64) {
		__builtin_prefetch(ss + i + 256);
		uint8x16x4_t v = vld1q_u8_x4(ss + i);
		vst1q_u8_x4(dd + i, v);
	}
}

/* 128-byte NEON bursts (8 q registers): fewer, longer bus reads */
static void cp_neon128(void *d, const void *s, size_t n)
{
	uint8_t *dd = d; const uint8_t *ss = s;
	for (size_t i = 0; i < n; i += 128) {
		uint8x16x4_t a = vld1q_u8_x4(ss + i), b = vld1q_u8_x4(ss + i + 64);
		vst1q_u8_x4(dd + i, a); vst1q_u8_x4(dd + i + 64, b);
	}
}

static void cp_words(void *d, const void *s, size_t n)
{
	uint32_t *dd = d; const volatile uint32_t *ss = s;
	for (size_t i = 0; i < n / 4; i++) dd[i] = ss[i];
}

static void run(const char *name, void (*f)(void *, const void *, size_t), void *d, const void *s, size_t n)
{
	f(d, s, n);
	double t0 = now(); int k = 0;
	while (now() - t0 < 1.0) { f(d, s, n); k++; }
	double dt = (now() - t0) / k;
	printf("%-12s %7.1f MB/s  %6.1f ms/frame (%zu bytes)\n", name, n / dt / 1e6, dt * 1e3, n);
}

int main(int argc, char **argv)
{
	size_t n = 640 * 960 * 4;
	int fd = -1;
	char path[32];
	for (int i = 128; i < 136 && fd < 0; i++) {
		snprintf(path, sizeof path, "/dev/dri/renderD%d", i);
		int f = open(path, O_RDWR);
		if (f < 0) continue;
		char nm[32] = {0}; struct drm_version v = { .name = nm, .name_len = sizeof nm - 1 };
		if (!ioctl(f, DRM_IOCTL_VERSION, &v) && !strcmp(nm, "powervr_sgx")) fd = f; else close(f);
	}
	if (fd < 0) { perror("no powervr_sgx render node"); return 1; }
	struct drm_powervr_sgx_ioctl_create_bo_args c = { .size = n, .flags = DRM_POWERVR_SGX_BO_ALLOW_CPU_ACCESS };
	if (ioctl(fd, DRM_IOCTL_POWERVR_SGX_CREATE_BO, &c)) { perror("create_bo"); return 1; }
	struct drm_powervr_sgx_ioctl_get_bo_mmap_offset_args o = { .handle = c.handle };
	if (ioctl(fd, DRM_IOCTL_POWERVR_SGX_GET_BO_MMAP_OFFSET, &o)) { perror("mmap_offset"); return 1; }
	uint8_t *bo = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, o.offset);
	if (bo == MAP_FAILED) { perror("mmap bo"); return 1; }
	memset(bo, 0x5a, n);
	uint8_t *ram = malloc(n); memset(ram, 0x33, n);
	uint8_t *dst = ram;
	int fb = argc > 1 && !strcmp(argv[1], "nofb") ? -1 : open("/dev/fb0", O_RDWR);
	uint8_t *fbm = fb >= 0 ? mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fb, 0) : MAP_FAILED;
	printf("BO -> RAM:\n");
	run("memcpy", (void *)memcpy, dst, bo, n);
	run("neon64", cp_neon, dst, bo, n);
	run("neon64+pld", cp_neon_pld, dst, bo, n);
	run("neon128", cp_neon128, dst, bo, n);
	run("words", cp_words, dst, bo, n);
	printf("RAM -> RAM:\n");
	uint8_t *ram2 = malloc(n);
	run("memcpy", (void *)memcpy, ram2, ram, n);
	if (fbm != MAP_FAILED) {
		uint8_t *save = malloc(n); memcpy(save, fbm, n);
		printf("BO -> fb0:\n");
		run("memcpy", (void *)memcpy, fbm, bo, n);
		run("neon128", cp_neon128, fbm, bo, n);
		printf("RAM -> fb0:\n");
		run("memcpy", (void *)memcpy, fbm, save, n);
		memcpy(fbm, save, n);
	}
	return 0;
}
