/*
 * gralloc.t4: Android 5.1 gralloc for the iPhone 4 on the mainline kernel.
 * Buffers: ashmem (as gralloc.default's). Framebuffer: RGBX_8888 to Android (the software GLES has EGL
 * configs for it; the panel is XRGB8888 = BGRX bytes), posted by converting into a KMS dumb buffer on
 * simpledrm's CRTC + DIRTYFB (the fb0 fbdev emulation is a deferred-I/O shadow at 23 MB/s, KMS ~5x faster).
 * Struct layouts: AOSP android-5.1.1_r1 hardware/libhardware + system/core headers (aosp-include/).
 */
#include <hardware/gralloc.h>
#include <hardware/fb.h>
#include <cutils/native_handle.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

extern int open(const char *, int, ...);
extern int ioctl(int, int, ...);
#ifdef T4_KK	/* KitKat bionic has no mmap64 */
extern void *mmap(void *, size_t, int, int, int, long);
#define mmap64(a, l, p, f, fd, o) mmap(a, l, p, f, fd, (off_t)(o))
#else
extern void *mmap64(void *, size_t, int, int, int, off64_t);
#endif
extern int munmap(void *, size_t);
extern int ashmem_create_region(const char *, size_t);
extern int __android_log_print(int, const char *, const char *, ...);
#define LOGI(...) __android_log_print(4, "gralloc.t4", __VA_ARGS__)
#define LOGE(...) __android_log_print(6, "gralloc.t4", __VA_ARGS__)
#define O_RDWR 2
#define O_CLOEXEC 02000000
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_FAILED ((void *)-1)

/* --- DRM KMS (uapi drm.h / drm_mode.h) --- */
#define DIOWR(nr, sz) (int)((3u << 30) | ((sz) << 16) | ('d' << 8) | (nr))
struct drm_mode_card_res { uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
	uint32_t count_fbs, count_crtcs, count_connectors, count_encoders, min_width, max_width, min_height, max_height; };
struct drm_mode_modeinfo { uint32_t clock; uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
	uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan; uint32_t vrefresh, flags, type; char name[32]; };
struct drm_mode_get_connector { uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
	uint32_t count_modes, count_props, count_encoders, encoder_id, connector_id, connector_type,
		 connector_type_id, connection, mm_width, mm_height, subpixel, pad; };
struct drm_mode_crtc { uint64_t set_connectors_ptr; uint32_t count_connectors, crtc_id, fb_id, x, y,
	gamma_size, mode_valid; struct drm_mode_modeinfo mode; };
struct drm_mode_create_dumb { uint32_t height, width, bpp, flags, handle, pitch; uint64_t size; };
struct drm_mode_map_dumb { uint32_t handle, pad; uint64_t offset; };
struct drm_mode_fb_cmd { uint32_t fb_id, width, height, pitch, bpp, depth, handle; };
struct drm_clip_rect { uint16_t x1, y1, x2, y2; };
struct drm_mode_fb_dirty_cmd { uint32_t fb_id, flags, color, num_clips; uint64_t clips_ptr; };
#define IOC_GETRESOURCES DIOWR(0xA0, sizeof(struct drm_mode_card_res))
#define IOC_SETCRTC      DIOWR(0xA2, sizeof(struct drm_mode_crtc))
#define IOC_GETCONNECTOR DIOWR(0xA7, sizeof(struct drm_mode_get_connector))
#define IOC_ADDFB        DIOWR(0xAE, sizeof(struct drm_mode_fb_cmd))
#define IOC_DIRTYFB      DIOWR(0xB1, sizeof(struct drm_mode_fb_dirty_cmd))
#define IOC_CREATE_DUMB  DIOWR(0xB2, sizeof(struct drm_mode_create_dumb))
#define IOC_MAP_DUMB     DIOWR(0xB3, sizeof(struct drm_mode_map_dumb))
struct drm_prime_handle { uint32_t handle, flags; int32_t fd; };
#define IOC_PRIME_HANDLE_TO_FD DIOWR(0x2d, sizeof(struct drm_prime_handle))
struct drm_gem_close { uint32_t handle, pad; };
/* CMA dma-heap + t4flip (zero-copy scanout, 2026-12-14) */
struct dma_heap_alloc { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; };
#define IOC_HEAP_ALLOC (int)((3u << 30) | (sizeof(struct dma_heap_alloc) << 16) | ('H' << 8) | 0x0)
#define IOC_T4FLIP_SHOW (int)((1u << 30) | (sizeof(int) << 16) | ('t' << 8) | 1)
#define IOC_GEM_CLOSE (int)((1u << 30) | (sizeof(struct drm_gem_close) << 16) | ('d' << 8) | 0x09)

extern char *getenv(const char *);
extern int dup(int);
/* KMS scanout state (fb device, SurfaceFlinger's process) */
static struct { int fd, ok; uint32_t fb_id, pitch, w, h; uint8_t *map; int prime_fd; uint64_t size; } kms = { -1, 0 };
static int flip_fd = -2, heap_fd = -2;	/* -2: not tried yet */
extern int access(const char *, int);
/* 2026-12-15 "half" composition: with /t4/fb-half the fb device is kms.w/2 x kms.h/2 (320x480), SurfaceFlinger
 * composes at that size and the EGL wrapper scales each frame 2x into the 640x960 CMA buffer the CLCD scans
 * (about half the GPU pixels: the layers are blended at 320x480). The fb buffers stay full-size underneath. */
static int fb_half(void)
{
	static int half = -1;
	if (half < 0)
		half = access("/t4/fb-half", 0) == 0;
	return half;
}

/* /dev/t4flip + the CMA heap, made by the t4-flip service: it may still be starting */
static int flip_ready(void)
{
	if (flip_fd == -2) {
		for (int i = 0; i < 40 && (flip_fd < 0 || heap_fd < 0); i++) {
			if (flip_fd < 0) flip_fd = open("/dev/t4flip", O_RDWR | O_CLOEXEC);
			if (heap_fd < 0) heap_fd = open("/dev/dma_heap/default_cma_region", O_RDWR | O_CLOEXEC);
			if (flip_fd < 0 || heap_fd < 0) usleep(50000);
		}
		if (flip_fd < 0 || heap_fd < 0) {
			LOGE("no t4flip / CMA heap: scanout through simpledrm (a copy a frame)");
			if (flip_fd >= 0) close(flip_fd);
			if (heap_fd >= 0) close(heap_fd);
			flip_fd = heap_fd = -1;
		}
	}
	return flip_fd >= 0 && heap_fd >= 0;
}

/* --- buffer handle --- */
#define T4_MAGIC 0x74346762 /* 't4gb' */
struct t4_handle {
	native_handle_t nh;
	int fd;                 /* ashmem */
	int magic, size, format, width, height, stride, usage;
	int base;               /* this process's mapping (0: not mapped) */
	int pid;
	int fbalias;            /* 3: fd is a CMA dma-buf the CLCD scans directly (t4flip): post = one ioctl
	                           1: fd is a dma-buf of the KMS scanout buffer (zero-copy SurfaceFlinger:
	                           the GPU renders BGRX straight into it; post = DIRTYFB, no copy)
	                           2: fd is a dma-buf of a KMS dumb buffer (an app's window buffer: drawn by
	                           the CPU, sampled in place by SurfaceFlinger's GPU, no upload) */
};
#define T4_NUM_INTS ((int)((sizeof(struct t4_handle) - sizeof(native_handle_t)) / sizeof(int)) - 1)

static int valid(buffer_handle_t h)
{
	const struct t4_handle *b = (const struct t4_handle *)h;
	return b && b->nh.version == (int)sizeof(native_handle_t) && b->nh.numFds == 1 &&
	       b->nh.numInts == T4_NUM_INTS && b->magic == T4_MAGIC;
}

static int bpp_of(int format)
{
	switch (format) {
	case HAL_PIXEL_FORMAT_RGBA_8888: case HAL_PIXEL_FORMAT_RGBX_8888: case HAL_PIXEL_FORMAT_BGRA_8888: return 4;
	case HAL_PIXEL_FORMAT_RGB_888: return 3;
	case HAL_PIXEL_FORMAT_RGB_565: case HAL_PIXEL_FORMAT_RAW_SENSOR: return 2;
	default: return 0; /* planar YUV: below */
	}
}

static int map_buf(struct t4_handle *b)
{
	if (!b->base) {
		void *p = mmap64(0, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
		if (p == MAP_FAILED) { LOGE("mmap %d bytes failed", b->size); return -errno; }
		b->base = (int)p;
	}
	return 0;
}

/* --- module --- */
static int gr_register(const gralloc_module_t *m, buffer_handle_t h)
{
	(void)m;
	if (!valid(h)) return -EINVAL;
	((struct t4_handle *)h)->base = 0; /* another process's address */
	if (((struct t4_handle *)h)->fbalias == 2 &&
	    !(((struct t4_handle *)h)->usage & (GRALLOC_USAGE_SW_READ_MASK | GRALLOC_USAGE_SW_WRITE_MASK)))
		return 0;	/* GPU-only dma-buf: mapped on first lock(), if any */
	return map_buf((struct t4_handle *)h);
}

static int gr_unregister(const gralloc_module_t *m, buffer_handle_t h)
{
	struct t4_handle *b = (struct t4_handle *)h;
	(void)m;
	if (!valid(h)) return -EINVAL;
	if (b->base) munmap((void *)b->base, b->size);
	b->base = 0;
	return 0;
}

static int gr_lock(const gralloc_module_t *m, buffer_handle_t h, int usage, int l, int t, int w, int hh,
		   void **vaddr)
{
	struct t4_handle *b = (struct t4_handle *)h;
	(void)m; (void)usage; (void)l; (void)t; (void)w; (void)hh;
	if (!valid(h)) return -EINVAL;
	if (map_buf(b)) return -ENOMEM;
	*vaddr = (void *)b->base;
	return 0;
}

static int gr_unlock(const gralloc_module_t *m, buffer_handle_t h)
{
	(void)m;
	return valid(h) ? 0 : -EINVAL;
}

/* --- alloc device --- */
static int gr_alloc(alloc_device_t *d, int w, int h, int format, int usage, buffer_handle_t *out, int *stride)
{
	int bpp = bpp_of(format), st, size;
	struct t4_handle *b;
	(void)d;
	if (w <= 0 || h <= 0) return -EINVAL;
	if (bpp) {
		st = (w + 7) & ~7;
		size = st * h * bpp;
	} else { /* YV12 / NV21 / flexible YUV: 4:2:0, luma stride 16-aligned */
		st = (w + 15) & ~15;
		size = st * h + 2 * (((st / 2 + 15) & ~15) * ((h + 1) / 2));
	}
	size = (size + 4095) & ~4095;
	b = calloc(1, sizeof(*b));
	if (!b) return -ENOMEM;
	if (!(usage & GRALLOC_USAGE_HW_FB) && (usage & GRALLOC_USAGE_HW_TEXTURE) && bpp == 4 &&
	    getenv("T4_NO_ZEROCOPY") == NULL) {
		/* phase 2: a dma-buf the GPU can sample in place. Rows exactly align(w, 32) texels apart: the
		 * SGX535's LINEAR texture layout, which Mesa sgx samples imports with (sgx_texture.c lin_import;
		 * its STRIDED form reads wrong / faults on this core, zctex 2026-12-13) */
		static int dfd = -2;
		if (dfd == -2)
			dfd = kms.ok ? kms.fd : open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
		int aw = (w + 31) & ~31;
		struct drm_mode_create_dumb cd = { .width = (uint32_t)aw, .height = (uint32_t)h, .bpp = 32 };
		if (dfd >= 0 && !ioctl(dfd, IOC_CREATE_DUMB, &cd) && cd.pitch == (uint32_t)aw * 4) {
			struct drm_prime_handle ph = { .handle = cd.handle, .flags = O_CLOEXEC | O_RDWR, .fd = -1 };
			int pe = ioctl(dfd, IOC_PRIME_HANDLE_TO_FD, &ph);
			struct drm_gem_close gc = { .handle = cd.handle };
			ioctl(dfd, IOC_GEM_CLOSE, &gc);	/* the dma-buf keeps the buffer */
			if (!pe && ph.fd >= 0) {
				b->fd = ph.fd;
				b->nh.version = sizeof(native_handle_t); b->nh.numFds = 1; b->nh.numInts = T4_NUM_INTS;
				b->magic = T4_MAGIC; b->size = (int)cd.size; b->format = format; b->width = w; b->height = h;
				b->stride = (int)cd.pitch / 4; b->usage = usage; b->pid = getpid(); b->fbalias = 2;
				/* GPU-only (no SW usage): mapped lazily in lock(), if ever (each 2.4 MB mmap in the
				 * allocator and in every registering process cost a window recreate) */
				if ((usage & (GRALLOC_USAGE_SW_READ_MASK | GRALLOC_USAGE_SW_WRITE_MASK)) && map_buf(b)) {
					close(b->fd); free(b); return -ENOMEM;
				}
				*out = (buffer_handle_t)b;
				*stride = b->stride;
				return 0;
			}
		} else if (dfd >= 0 && cd.handle) {
			struct drm_gem_close gc = { .handle = cd.handle };
			ioctl(dfd, IOC_GEM_CLOSE, &gc);
		}
		/* else: ashmem below (texture upload path) */
	}
	if ((usage & GRALLOC_USAGE_HW_FB) && kms.ok && bpp == 4 &&
	    ((w == (int)kms.w && h == (int)kms.h) || (fb_half() && w == (int)kms.w / 2 && h == (int)kms.h / 2)) &&
	    getenv("T4_NO_ZEROCOPY") == NULL && flip_ready()) {
		struct dma_heap_alloc ha = { .len = (uint64_t)kms.pitch * kms.h, .fd_flags = O_RDWR | O_CLOEXEC };
		if (!ioctl(heap_fd, IOC_HEAP_ALLOC, &ha)) {
			b->fd = (int)ha.fd;
			b->nh.version = sizeof(native_handle_t); b->nh.numFds = 1; b->nh.numInts = T4_NUM_INTS;
			b->magic = T4_MAGIC; b->size = (int)ha.len; b->format = format; b->width = w; b->height = h;
			b->stride = (int)kms.pitch / 4; b->usage = usage; b->pid = getpid(); b->fbalias = 3;
			if (map_buf(b)) { close(b->fd); free(b); return -ENOMEM; }
			*out = (buffer_handle_t)b;
			*stride = b->stride;
			LOGI("fb buffer = CMA dma-buf scanned directly (t4flip), stride %d", b->stride);
			return 0;
		}
		LOGE("CMA alloc %u bytes failed", (unsigned)ha.len);
	}
	if ((usage & GRALLOC_USAGE_HW_FB) && kms.ok && kms.prime_fd >= 0 && getenv("T4_NO_ZEROCOPY") == NULL &&
	    w == (int)kms.w && h == (int)kms.h && bpp == 4) {
		b->fd = dup(kms.prime_fd);
		if (b->fd >= 0) {
			b->nh.version = sizeof(native_handle_t); b->nh.numFds = 1; b->nh.numInts = T4_NUM_INTS;
			b->magic = T4_MAGIC; b->size = (int)kms.size; b->format = format; b->width = w; b->height = h;
			b->stride = (int)kms.pitch / 4; b->usage = usage; b->pid = getpid(); b->fbalias = 1;
			b->base = (int)kms.map;	/* same process as the fb device: its mapping */
			*out = (buffer_handle_t)b;
			*stride = b->stride;
			LOGI("fb buffer = scanout dma-buf (zero-copy), stride %d", b->stride);
			return 0;
		}
	}
	b->fd = ashmem_create_region("gralloc-buffer", size);
	if (b->fd < 0) { LOGE("ashmem %d bytes failed", size); free(b); return -ENOMEM; }
	b->nh.version = sizeof(native_handle_t);
	b->nh.numFds = 1;
	b->nh.numInts = T4_NUM_INTS;
	b->magic = T4_MAGIC; b->size = size; b->format = format; b->width = w; b->height = h;
	b->stride = st; b->usage = usage; b->pid = getpid();
	if (map_buf(b)) { close(b->fd); free(b); return -ENOMEM; }
	*out = (buffer_handle_t)b;
	*stride = st;
	return 0;
}

static int gr_free(alloc_device_t *d, buffer_handle_t h)
{
	struct t4_handle *b = (struct t4_handle *)h;
	(void)d;
	if (!valid(h)) return -EINVAL;
	if (b->base && !(b->fbalias && b->base == (int)kms.map)) munmap((void *)b->base, b->size);
	close(b->fd);
	free(b);
	return 0;
}

static int dev_close(struct hw_device_t *d) { free(d); return 0; }

/* --- framebuffer: KMS present --- */

static int kms_open(void)
{
	char path[32];
	for (int i = 0; i < 4 && !kms.ok; i++) {
		uint32_t conn[4], crtc[4];
		struct drm_mode_modeinfo modes[4];
		struct drm_mode_card_res r;
		struct drm_mode_get_connector c;
		path[0] = 0;
		memcpy(path, "/dev/dri/card0", 15); path[13] = '0' + i;
		kms.fd = open(path, O_RDWR | O_CLOEXEC);
		if (kms.fd < 0) continue;
		memset(&r, 0, sizeof r);
		if (ioctl(kms.fd, IOC_GETRESOURCES, &r) || !r.count_connectors || !r.count_crtcs) goto next;
		r.count_connectors = r.count_connectors > 4 ? 4 : r.count_connectors;
		r.count_crtcs = r.count_crtcs > 4 ? 4 : r.count_crtcs;
		r.count_fbs = r.count_encoders = 0;
		r.connector_id_ptr = (uintptr_t)conn; r.crtc_id_ptr = (uintptr_t)crtc;
		if (ioctl(kms.fd, IOC_GETRESOURCES, &r)) goto next;
		memset(&c, 0, sizeof c); c.connector_id = conn[0];
		if (ioctl(kms.fd, IOC_GETCONNECTOR, &c) || !c.count_modes) goto next;
		c.count_modes = c.count_modes > 4 ? 4 : c.count_modes; c.modes_ptr = (uintptr_t)modes;
		c.count_props = c.count_encoders = 0;
		if (ioctl(kms.fd, IOC_GETCONNECTOR, &c)) goto next;
		struct drm_mode_create_dumb cd = { .width = modes[0].hdisplay, .height = modes[0].vdisplay, .bpp = 32 };
		if (ioctl(kms.fd, IOC_CREATE_DUMB, &cd)) goto next;
		struct drm_mode_fb_cmd f = { .width = cd.width, .height = cd.height, .pitch = cd.pitch, .bpp = 32,
					     .depth = 24, .handle = cd.handle };
		struct drm_mode_map_dumb md = { .handle = cd.handle };
		if (ioctl(kms.fd, IOC_ADDFB, &f) || ioctl(kms.fd, IOC_MAP_DUMB, &md)) goto next;
		void *p = mmap64(0, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, kms.fd, md.offset);
		if (p == MAP_FAILED) goto next;
		struct drm_mode_crtc sc = { .set_connectors_ptr = (uintptr_t)conn, .count_connectors = 1,
					    .crtc_id = crtc[0], .fb_id = f.fb_id, .mode_valid = 1, .mode = modes[0] };
		if (ioctl(kms.fd, IOC_SETCRTC, &sc)) { LOGE("SETCRTC failed (not DRM master?)"); munmap(p, cd.size); goto next; }
		kms.map = p; kms.fb_id = f.fb_id; kms.pitch = cd.pitch; kms.w = cd.width; kms.h = cd.height;
		kms.size = cd.size;
		struct drm_prime_handle ph = { .handle = cd.handle, .flags = O_CLOEXEC | O_RDWR, .fd = -1 };
		kms.prime_fd = ioctl(kms.fd, IOC_PRIME_HANDLE_TO_FD, &ph) ? -1 : ph.fd;
		if (kms.prime_fd < 0) LOGE("PRIME export of the scanout buffer failed: no zero-copy");
		kms.ok = 1;
		LOGI("KMS present on %s: %ux%u pitch %u", path, kms.w, kms.h, kms.pitch);
		break;
	next:
		close(kms.fd); kms.fd = -1;
	}
	return kms.ok;
}

static int fb_post(struct framebuffer_device_t *dev, buffer_handle_t h)
{
	struct t4_handle *b = (struct t4_handle *)h;
	(void)dev;
	if (!valid(h) || !kms.ok) return -EINVAL;
	if (b->fbalias == 3) {	/* the GPU rendered into a CMA buffer: point the CLCD at it, no copy */
		if (ioctl(flip_fd, IOC_T4FLIP_SHOW, b->fd)) { LOGE("t4flip failed: %d", errno); return -errno; }
		return 0;
	}
	if (b->fbalias) {	/* the GPU already rendered into the scanout buffer: just flush it to the panel */
		struct drm_clip_rect clip = { 0, 0, (uint16_t)kms.w, (uint16_t)kms.h };
		struct drm_mode_fb_dirty_cmd dc = { .fb_id = kms.fb_id, .num_clips = 1, .clips_ptr = (uintptr_t)&clip };
		ioctl(kms.fd, IOC_DIRTYFB, &dc);
		return 0;
	}
	if (map_buf(b)) return -ENOMEM;
	unsigned w = b->width < (int)kms.w ? (unsigned)b->width : kms.w;
	unsigned hh = b->height < (int)kms.h ? (unsigned)b->height : kms.h;
	for (unsigned y = 0; y < hh; y++) { /* RGBX (R,G,B,X bytes) -> XRGB8888 (B,G,R,X): swap R and B */
		const uint32_t *s = (const uint32_t *)(b->base + y * b->stride * 4);
		uint32_t *d = (uint32_t *)(kms.map + y * kms.pitch);
		for (unsigned x = 0; x < w; x++) {
			uint32_t p = s[x];
			d[x] = (p & 0xff00ff00u) | (p >> 16 & 0xff) | (p & 0xff) << 16;
		}
	}
	struct drm_clip_rect clip = { 0, 0, (uint16_t)w, (uint16_t)hh };
	struct drm_mode_fb_dirty_cmd dc = { .fb_id = kms.fb_id, .num_clips = 1, .clips_ptr = (uintptr_t)&clip };
	ioctl(kms.fd, IOC_DIRTYFB, &dc);
	return 0;
}

static int fb_swap_interval(struct framebuffer_device_t *d, int i) { (void)d; (void)i; return 0; }

static int gr_open(const hw_module_t *mod, const char *name, hw_device_t **out)
{
	if (!strcmp(name, GRALLOC_HARDWARE_GPU0)) {
		alloc_device_t *d = calloc(1, sizeof(*d));
		if (!d) return -ENOMEM;
		d->common.tag = HARDWARE_DEVICE_TAG; d->common.version = 0;
		d->common.module = (hw_module_t *)mod; d->common.close = dev_close;
		d->alloc = gr_alloc; d->free = gr_free;
		*out = &d->common;
		return 0;
	}
	if (!strcmp(name, GRALLOC_HARDWARE_FB0)) {
		if (!kms_open()) return -EINVAL;
		framebuffer_device_t *f = calloc(1, sizeof(*f));
		if (!f) return -ENOMEM;
		f->common.tag = HARDWARE_DEVICE_TAG; f->common.version = 0;
		f->common.module = (hw_module_t *)mod; f->common.close = dev_close;
		*(uint32_t *)&f->flags = 0;
		int hv = fb_half() && flip_ready();	/* half composition needs the CMA flip path */
		*(uint32_t *)&f->width = hv ? kms.w / 2 : kms.w; *(uint32_t *)&f->height = hv ? kms.h / 2 : kms.h;
		*(int *)&f->stride = hv ? (int)kms.pitch / 4 : (int)((kms.w + 7) & ~7);
		if (hv)
			LOGI("fb device %ux%u (half composition, scanout %ux%u)", kms.w / 2, kms.h / 2, kms.w, kms.h);
		*(int *)&f->format = HAL_PIXEL_FORMAT_RGBX_8888;
		*(float *)&f->xdpi = hv ? 163.0f : 326.0f; *(float *)&f->ydpi = hv ? 163.0f : 326.0f; *(float *)&f->fps = 60.0f;
		*(int *)&f->minSwapInterval = 0; *(int *)&f->maxSwapInterval = 1;
		*(int *)&f->numFramebuffers = 2;
		f->setSwapInterval = fb_swap_interval;
		f->post = fb_post;
		*out = &f->common;
		return 0;
	}
	return -EINVAL;
}

static struct hw_module_methods_t gr_methods = { .open = gr_open };

__attribute__((visibility("default")))
struct gralloc_module_t HAL_MODULE_INFO_SYM = {
	.common = {
		.tag = HARDWARE_MODULE_TAG,
		.version_major = 1, .version_minor = 0,
		.id = GRALLOC_HARDWARE_MODULE_ID,
		.name = "iPhone 4 gralloc (ashmem + KMS)",
		.author = "iphone33-android",
		.methods = &gr_methods,
	},
	.registerBuffer = gr_register,
	.unregisterBuffer = gr_unregister,
	.lock = gr_lock,
	.unlock = gr_unlock,
};
