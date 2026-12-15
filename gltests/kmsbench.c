/* kmsbench: frame upload speed through KMS on simpledrm (card0): dumb buffer (cached shmem) + DIRTYFB,
 * vs the fb0 fbdev emulation. Takes the screen for ~3 s, then gives it back (fbdev restores on close). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "drm.h"
#include "drm_mode.h"

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(void)
{
	int fd = open("/dev/dri/card0", O_RDWR);
	if (fd < 0) { perror("card0"); return 1; }
	uint32_t conn_ids[4], crtc_ids[4], enc_ids[4], fb_ids[4];
	struct drm_mode_card_res r = {0};
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r)) { perror("getres"); return 1; }
	r.connector_id_ptr = (uintptr_t)conn_ids; r.crtc_id_ptr = (uintptr_t)crtc_ids;
	r.encoder_id_ptr = (uintptr_t)enc_ids; r.fb_id_ptr = (uintptr_t)fb_ids;
	if (r.count_connectors > 4) r.count_connectors = 4;
	if (r.count_crtcs > 4) r.count_crtcs = 4;
	if (r.count_encoders > 4) r.count_encoders = 4;
	if (r.count_fbs > 4) r.count_fbs = 4;
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r)) { perror("getres2"); return 1; }
	struct drm_mode_modeinfo modes[4];
	struct drm_mode_get_connector c = { .connector_id = conn_ids[0] };
	ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c);
	c.modes_ptr = (uintptr_t)modes; if (c.count_modes > 4) c.count_modes = 4;
	c.count_props = 0; c.count_encoders = 0;
	if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || !c.count_modes) { perror("getconnector"); return 1; }
	unsigned w = modes[0].hdisplay, h = modes[0].vdisplay;
	printf("connector %u, crtc %u, mode %ux%u\n", conn_ids[0], crtc_ids[0], w, h);
	struct drm_mode_create_dumb d = { .width = w, .height = h, .bpp = 32 };
	if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &d)) { perror("create_dumb"); return 1; }
	struct drm_mode_fb_cmd f = { .width = w, .height = h, .pitch = d.pitch, .bpp = 32, .depth = 24, .handle = d.handle };
	if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &f)) { perror("addfb"); return 1; }
	struct drm_mode_map_dumb m = { .handle = d.handle };
	if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &m)) { perror("map_dumb"); return 1; }
	uint8_t *p = mmap(NULL, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, m.offset);
	if (p == MAP_FAILED) { perror("mmap"); return 1; }
	struct drm_mode_crtc sc = { .crtc_id = crtc_ids[0], .fb_id = f.fb_id, .set_connectors_ptr = (uintptr_t)conn_ids,
		.count_connectors = 1, .mode = modes[0], .mode_valid = 1 };
	if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc)) { perror("setcrtc (master?)"); return 1; }
	size_t n = (size_t)d.pitch * h;
	uint8_t *src[2] = { malloc(n), malloc(n) };
	for (size_t i = 0; i < n; i += 4) { *(uint32_t *)(src[0] + i) = 0xff203040; *(uint32_t *)(src[1] + i) = 0xff406080; }
	struct drm_clip_rect clip = { 0, 0, w, h };
	struct drm_mode_fb_dirty_cmd dc = { .fb_id = f.fb_id, .num_clips = 1, .clips_ptr = (uintptr_t)&clip };
	int k = 0; double t0 = now(), tcopy = 0, tdirty = 0;
	while (now() - t0 < 2.0) {
		double a = now();
		memcpy(p, src[k & 1], n);
		double b = now();
		if (ioctl(fd, DRM_IOCTL_MODE_DIRTYFB, &dc)) { perror("dirtyfb"); break; }
		tdirty += now() - b; tcopy += b - a; k++;
	}
	double dt = (now() - t0) / k;
	printf("KMS dumb+DIRTYFB: %.1f ms/frame (%.1f fps): memcpy %.1f ms, dirtyfb %.1f ms\n",
	       dt * 1e3, 1 / dt, tcopy / k * 1e3, tdirty / k * 1e3);
	close(fd);	/* the fbdev console/X screen comes back */
	return 0;
}
