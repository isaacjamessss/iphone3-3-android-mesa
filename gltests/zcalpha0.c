/* zcalpha: alpha written into an IMPORTED window-style buffer (the zero-copy path apps use): a CMA dma-buf
 * (gralloc's heap) imported by Mesa's eglT4PbufferDmabuf(fd, stride, AR24), cleared to (0,0,0,0), then to
 * (0.2,0.4,0.6,0.5); raw bytes read back through mmap. BGRA byte order in memory. */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
struct dma_heap_alloc { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; };
#define IOC_HEAP_ALLOC (int)((3u << 30) | (sizeof(struct dma_heap_alloc) << 16) | ('H' << 8) | 0x0)
#define AR24 0x34325241
#define XR24 0x34325258
int main(int argc, char **argv) {
	unsigned fourcc = argc > 1 && argv[1][0] == 'x' ? XR24 : AR24;
	const int W = 64, H = 64, stride = W * 4;
	int hf = open("/dev/dma_heap/default_cma_region", O_RDWR);
	struct dma_heap_alloc ha = { .len = stride * H, .fd_flags = O_RDWR | O_CLOEXEC };
	if (hf < 0 || ioctl(hf, IOC_HEAP_ALLOC, &ha)) { perror("dma_heap"); return 1; }
	void *m = dlopen("/system/lib/libEGL_sgxmesa.so", RTLD_NOW);
	if (!m) { printf("dlopen: %s\n", dlerror()); return 1; }
#define S(n) __typeof__(n) *p_##n = dlsym(m, #n)
	S(eglGetDisplay); S(eglInitialize); S(eglChooseConfig); S(eglCreatePbufferSurface); S(eglCreateContext); S(eglMakeCurrent); S(eglGetProcAddress);
	EGLBoolean (*dmabuf)(EGLint, EGLint, EGLint) = dlsym(m, "eglT4PbufferDmabuf");
	EGLDisplay d = p_eglGetDisplay(EGL_DEFAULT_DISPLAY); p_eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_NONE };
	EGLConfig cf; EGLint n = 0; p_eglChooseConfig(d, at, &cf, 1, &n);
	if (!dmabuf || !dmabuf(ha.fd, stride, fourcc)) { printf("eglT4PbufferDmabuf failed\n"); return 1; }
	EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE }; EGLSurface s = p_eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE }; EGLContext x = p_eglCreateContext(d, cf, EGL_NO_CONTEXT, ca);
	if (!s || !p_eglMakeCurrent(d, s, s, x)) { printf("surface/makecurrent failed\n"); return 1; }
	void (*cc)(float, float, float, float) = (void *)p_eglGetProcAddress("glClearColor");
	void (*cl)(GLbitfield) = (void *)p_eglGetProcAddress("glClear"); void (*fin)(void) = (void *)p_eglGetProcAddress("glFinish");
	void (*vp)(int, int, int, int) = (void *)p_eglGetProcAddress("glViewport");
	uint8_t *px = mmap(0, ha.len, PROT_READ, MAP_SHARED, ha.fd, 0);
	vp(0, 0, W, H);
	cc(0, 0, 0, 0); cl(GL_COLOR_BUFFER_BIT); fin();
	printf("%s import (CONFIG A0), clear(0,0,0,0):        bytes B G R A = %02x %02x %02x %02x (want 00 00 00 00)\n", fourcc == AR24 ? "AR24" : "XR24", px[0], px[1], px[2], px[3]);
	cc(0.2f, 0.4f, 0.6f, 0.5f); cl(GL_COLOR_BUFFER_BIT); fin();
	printf("%s import (CONFIG A0), clear(.2,.4,.6,.5):    bytes B G R A = %02x %02x %02x %02x (want 99 66 33 80)\n", fourcc == AR24 ? "AR24" : "XR24", px[0], px[1], px[2], px[3]);
	return 0;
}
