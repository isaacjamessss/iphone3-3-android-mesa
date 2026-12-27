/*
 * libEGL_t4sgx.so -- Android (5.1, and later 4.4) EGL driver for the iPhone 4's SGX535, on top of
 * Mesa's sgx gallium driver (libEGL_sgxmesa.so, surfaceless platform, /dev/dri/renderD128).
 * 2026-12-12, first version, untested on the phone.
 *
 * Android's EGL loader (/system/lib/egl/egl.cfg "0 0 t4sgx") dlopens this library and dlsyms every
 * EGL entry point; GL entry points it does not find in libGLESv2_t4sgx.so come from our
 * eglGetProcAddress (-> Mesa's).  What Mesa cannot do on Android 5.1 (its android platform needs
 * Android 8+), this layer does:
 *
 *  - window surfaces: an EGL window surface is a Mesa pbuffer of the window's size; eglSwapBuffers
 *    reads it back (glReadPixels) into a buffer dequeued from the ANativeWindow (gralloc lock, CPU
 *    copy, rows flipped) and queues it.  One CPU copy per frame; the rendering itself is on the GPU.
 *    Android's own libEGL wrapper connects/disconnects the window and sets its buffer format.
 *  - EGL_NATIVE_BUFFER_ANDROID images (SurfaceFlinger composites app buffers through them): an image
 *    remembers the ANativeWindowBuffer; glEGLImageTargetTexture2DOES uploads its pixels into a GL
 *    texture owned by the image, makes a real Mesa EGLImage of that texture (EGL_GL_TEXTURE_2D_KHR)
 *    and binds that to the caller's target (GL_TEXTURE_2D or GL_TEXTURE_EXTERNAL_OES).
 *  - configs: every Mesa pbuffer config also claims EGL_WINDOW_BIT, with an Android pixel format
 *    as EGL_NATIVE_VISUAL_ID; Android-only config attributes are dropped before eglChooseConfig.
 *  - the extension string: Mesa's, without EGL_ANDROID_native_fence_sync, plus the image ones.
 */
#define LOG_TAG "t4sgx"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <system/window.h>
#include <hardware/gralloc.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define EXPORT __attribute__((visibility("default")))

#ifndef EGL_NATIVE_BUFFER_ANDROID
#define EGL_NATIVE_BUFFER_ANDROID 0x3140
#endif
#ifndef EGL_RECORDABLE_ANDROID
#define EGL_RECORDABLE_ANDROID 0x3142
#endif
#ifndef EGL_FRAMEBUFFER_TARGET_ANDROID
#define EGL_FRAMEBUFFER_TARGET_ANDROID 0x3147
#endif
/* NOT in /system/lib/egl: the 4.4+ loader takes the first libEGL_*.so it finds there */
#define MESA_EGL "/system/lib/libEGL_sgxmesa.so"

/* ---- Mesa entry points ------------------------------------------------------------------------ */
static void *mesa;
static pthread_once_t once = PTHREAD_ONCE_INIT;
#define M(name) static __typeof__(name) *m_##name
M(eglGetError); M(eglGetDisplay); M(eglInitialize); M(eglTerminate); M(eglQueryString);
M(eglGetConfigs); M(eglChooseConfig); M(eglGetConfigAttrib); M(eglCreatePbufferSurface);
M(eglDestroySurface); M(eglQuerySurface); M(eglBindAPI); M(eglQueryAPI); M(eglWaitClient);
M(eglReleaseThread); M(eglCreatePbufferFromClientBuffer); M(eglSurfaceAttrib); M(eglBindTexImage);
M(eglReleaseTexImage); M(eglSwapInterval); M(eglCreateContext); M(eglDestroyContext);
M(eglMakeCurrent); M(eglGetCurrentContext); M(eglGetCurrentSurface); M(eglGetCurrentDisplay);
M(eglQueryContext); M(eglWaitGL); M(eglWaitNative); M(eglSwapBuffers); M(eglCopyBuffers);
M(eglGetProcAddress);
static PFNEGLCREATEIMAGEKHRPROC m_eglCreateImageKHR;
static PFNEGLDESTROYIMAGEKHRPROC m_eglDestroyImageKHR;
static EGLBoolean (*m_eglT4PbufferDmabuf)(EGLint fd, EGLint stride, EGLint fourcc);	/* our Mesa patch */
static EGLBoolean (*m_eglT4PbufferBind)(EGLDisplay, EGLSurface, EGLint slot, EGLint fd, EGLint stride, EGLint fourcc);
static EGLBoolean (*m_eglT4SwapPbuffer)(EGLDisplay, EGLSurface);	/* 2026-12-15: real end of frame (MSAA resolve) */
static EGLBoolean (*m_eglT4ImageChanged)(EGLDisplay, EGLImageKHR);
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC m_glEGLImageTargetTexture2DOES;
static PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC m_glEGLImageTargetRenderbufferStorageOES;
/* GL functions this layer uses itself */
static void (*g_ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void (*g_GenTextures)(GLsizei, GLuint *);
static void (*g_DeleteTextures)(GLsizei, const GLuint *);
static void (*g_BindTexture)(GLenum, GLuint);
static void (*g_GetIntegerv)(GLenum, GLint *);
static void (*g_TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
static void (*g_TexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
static void (*g_TexParameteri)(GLenum, GLenum, GLint);
static void (*g_PixelStorei)(GLenum, GLint);
static void (*g_Finish)(void);
static void (*g_Flush)(void);
static void (*g_BindFramebuffer)(GLenum, GLuint);	/* GLES2 only */

static const gralloc_module_t *gralloc;

static void *mesa_sym(const char *n)
{
	void *p = dlsym(mesa, n);
	if (!p && m_eglGetProcAddress)
		p = (void *)m_eglGetProcAddress(n);
	if (!p)
		LOGE("Mesa has no %s", n);
	return p;
}

static void load(void)
{
	mesa = dlopen(MESA_EGL, RTLD_NOW | RTLD_LOCAL);
	if (!mesa) {
		LOGE("dlopen %s: %s", MESA_EGL, dlerror());
		return;
	}
#define L(name) m_##name = (__typeof__(m_##name))dlsym(mesa, #name)
	L(eglGetProcAddress);
	L(eglGetError); L(eglGetDisplay); L(eglInitialize); L(eglTerminate); L(eglQueryString);
	L(eglGetConfigs); L(eglChooseConfig); L(eglGetConfigAttrib); L(eglCreatePbufferSurface);
	L(eglDestroySurface); L(eglQuerySurface); L(eglBindAPI); L(eglQueryAPI); L(eglWaitClient);
	L(eglReleaseThread); L(eglCreatePbufferFromClientBuffer); L(eglSurfaceAttrib); L(eglBindTexImage);
	L(eglReleaseTexImage); L(eglSwapInterval); L(eglCreateContext); L(eglDestroyContext);
	L(eglMakeCurrent); L(eglGetCurrentContext); L(eglGetCurrentSurface); L(eglGetCurrentDisplay);
	L(eglQueryContext); L(eglWaitGL); L(eglWaitNative); L(eglSwapBuffers); L(eglCopyBuffers);
#undef L
	m_eglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC)mesa_sym("eglCreateImageKHR");
	m_eglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC)mesa_sym("eglDestroyImageKHR");
	m_eglT4PbufferDmabuf = (__typeof__(m_eglT4PbufferDmabuf))dlsym(mesa, "eglT4PbufferDmabuf");
	m_eglT4PbufferBind = (__typeof__(m_eglT4PbufferBind))dlsym(mesa, "eglT4PbufferBind");
	m_eglT4SwapPbuffer = (__typeof__(m_eglT4SwapPbuffer))dlsym(mesa, "eglT4SwapPbuffer");
	m_eglT4ImageChanged = (__typeof__(m_eglT4ImageChanged))dlsym(mesa, "eglT4ImageChanged");
	m_glEGLImageTargetTexture2DOES = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)mesa_sym("glEGLImageTargetTexture2DOES");
	m_glEGLImageTargetRenderbufferStorageOES =
		(PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC)mesa_sym("glEGLImageTargetRenderbufferStorageOES");
#define G(var, name) var = (__typeof__(var))mesa_sym(name)
	G(g_ReadPixels, "glReadPixels"); G(g_GenTextures, "glGenTextures");
	G(g_DeleteTextures, "glDeleteTextures"); G(g_BindTexture, "glBindTexture");
	G(g_GetIntegerv, "glGetIntegerv"); G(g_TexImage2D, "glTexImage2D");
	G(g_TexSubImage2D, "glTexSubImage2D"); G(g_TexParameteri, "glTexParameteri");
	G(g_PixelStorei, "glPixelStorei"); G(g_Finish, "glFinish"); G(g_Flush, "glFlush");
	G(g_BindFramebuffer, "glBindFramebuffer");
#undef G
	{	/* gralloc, to reach window and image buffers with the CPU */
		void *hw = dlopen("libhardware.so", RTLD_NOW);
		int (*get)(const char *, const struct hw_module_t **) = hw ? dlsym(hw, "hw_get_module") : NULL;
		const struct hw_module_t *mod = NULL;
		if (get && !get(GRALLOC_HARDWARE_MODULE_ID, &mod))
			gralloc = (const gralloc_module_t *)mod;
		else
			LOGE("no gralloc module");
	}
	LOGI("Mesa sgx loaded (%s)", MESA_EGL);
}
#define READY() (pthread_once(&once, load), mesa != NULL)

/* ---- window surfaces --------------------------------------------------------------------------- */
struct wsurf {
	struct wsurf *next;
	EGLDisplay dpy;
	EGLSurface pb;		/* the Mesa pbuffer that stands for the window */
	EGLConfig cfg;
	ANativeWindow *win;
	int w, h;
	uint8_t *tmp;		/* glReadPixels target, w*h*4 */
	int zc;			/* 1: the pbuffer IS the KMS scanout buffer (gralloc fbalias 1)
				 * 2: an app window rendering straight into its own dma-buf buffers (fbalias 2) */
	ANativeWindowBuffer_t *held;	/* zc 2: the dequeued buffer being rendered into */
	int kind;			/* zc 2: gralloc fbalias of its buffers (2 app window, 3 CMA framebuffer) */
	int fourcc;			/* zc 2: the buffers' DRM format */
	int samples;			/* the config's EGL_SAMPLES: > 1 renders to a private MSAA buffer */
	buffer_handle_t slots[4];	/* zc 2: which buffer each Mesa import slot holds */
	/* 2026-12-23, asynchronous flips (kind 3): the framebuffers' dma-bufs plus one of our own, used in turn
	 * whatever handle SurfaceFlinger passes (its NUM_FRAMEBUFFER_SURFACE_BUFFERS is 2, compiled in). The
	 * handle queued gets the fd of the buffer just drawn, which gralloc's post then finds queued already */
	int async, npool, pcur;		/* pcur: the one being drawn */
	int pool[3];
	int pstride;
};

#define T4H_OK(nh) ((nh) && (nh)->numFds == 1 && (nh)->numInts >= 10 && (nh)->data[1] == 0x74346762)
#define AR24 0x34325241	/* DRM ARGB8888 = HAL BGRA_8888 bytes */

/* zc 2: point the window's pbuffer at buf (a Mesa import slot per buffer) */
static int bind_held(struct wsurf *ws, ANativeWindowBuffer_t *buf)
{
	int slot = -1, reimport = 0;
	for (int i = 0; i < 4; i++)
		if (ws->slots[i] == buf->handle) { slot = i; break; }
	if (slot < 0) {
		for (int i = 0; i < 4 && slot < 0; i++)
			if (!ws->slots[i]) slot = i;
		if (slot < 0) {	/* a 5th buffer: the window reallocated; reuse a slot not current */
			for (int i = 0; i < 4 && slot < 0; i++)
				if (ws->held && ws->slots[i] != ws->held->handle) slot = i;
			reimport = 1;
		}
		ws->slots[slot] = buf->handle;
	}
	const native_handle_t *nh = buf->handle;
	if (!m_eglT4PbufferBind(ws->dpy, ws->pb, slot | (reimport ? 0x100 : 0), nh->data[0], buf->stride * 4, ws->fourcc)) {
		LOGE("window buffer bind (slot %d) failed", slot);
		return -1;
	}
	/* Mesa only re-fetches the drawable's buffer when it is made current anew (the same surface
	 * again is a no-op): release and rebind, or every frame lands in the first buffer while the
	 * buffers handed to SurfaceFlinger alternate = flicker (bindtest 2026-12-14) */
	EGLContext cur = m_eglGetCurrentContext();
	if (cur != EGL_NO_CONTEXT && m_eglGetCurrentSurface(EGL_DRAW) == ws->pb) {
		EGLSurface rd = m_eglGetCurrentSurface(EGL_READ);
		m_eglMakeCurrent(ws->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		m_eglMakeCurrent(ws->dpy, ws->pb, rd, cur);
	}
	ws->held = buf;
	return 0;
}
static void wait_fence(int fd);
/* --- asynchronous flips: /dev/t4flip (mainline/src/t4flip/t4flip.c) + a third CMA framebuffer ---------------- */
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/system_properties.h>
struct t4_heap_alloc { uint64_t len; uint32_t fd, fd_flags; uint64_t heap_flags; };
#define T4_HEAP_ALLOC (int)((3u << 30) | (sizeof(struct t4_heap_alloc) << 16) | ('H' << 8) | 0x0)
#define T4FLIP_IOC(nr) (int)((1u << 30) | (sizeof(int) << 16) | ('t' << 8) | (nr))
#define T4FLIP_QUEUE T4FLIP_IOC(2)
#define T4FLIP_RETIRE T4FLIP_IOC(3)
static int flipfd = -1;

/* point the pbuffer at pool buffer i (Mesa import slot i), rebinding the context as bind_held does */
static int bind_pool(struct wsurf *ws, int i)
{
	if (!m_eglT4PbufferBind(ws->dpy, ws->pb, i, ws->pool[i], ws->pstride, ws->fourcc)) {
		LOGE("async flip: bind of framebuffer %d failed", i);
		return -1;
	}
	EGLContext cur = m_eglGetCurrentContext();
	if (cur != EGL_NO_CONTEXT && m_eglGetCurrentSurface(EGL_DRAW) == ws->pb) {
		EGLSurface rd = m_eglGetCurrentSurface(EGL_READ);
		m_eglMakeCurrent(ws->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		m_eglMakeCurrent(ws->dpy, ws->pb, rd, cur);
	}
	ws->pcur = i;
	return 0;
}

/* a framebuffer surface just made (Mesa slot 0 = first's buffer): the pool, or async stays 0 and present() finishes
 * and posts as before. Off: setprop debug.t4.asyncflip 0, then restart the framework. */
static void async_init(struct wsurf *ws, ANativeWindowBuffer_t *first)
{
	const native_handle_t *nh = first->handle;
	char v[PROP_VALUE_MAX] = "";
	struct t4_heap_alloc ha = { .len = (uint64_t)nh->data[2], .fd_flags = O_RDWR | O_CLOEXEC };
	int bad = -1;

	__system_property_get("debug.t4.asyncflip", v);
	if (v[0] == '0')
		return;
	if (flipfd < 0)
		flipfd = open("/dev/t4flip", O_RDWR | O_CLOEXEC);
	/* an old module: ENOTTY; ours: EBADF for fd -1 */
	if (flipfd < 0 || !ioctl(flipfd, T4FLIP_RETIRE, bad) || errno != EBADF) {
		LOGI("async flip: no support in /dev/t4flip (%d)", errno);
		goto off;
	}
	int heap = open("/dev/dma_heap/default_cma_region", O_RDWR | O_CLOEXEC);
	int e = heap < 0 ? -1 : ioctl(heap, T4_HEAP_ALLOC, &ha);
	if (heap >= 0)
		close(heap);
	if (e) {
		LOGE("async flip: no memory for a third framebuffer (%d)", errno);
		goto off;
	}
	ws->pool[0] = dup(nh->data[0]);	/* our own descriptors: the handles' ones change hands below */
	ws->pool[1] = (int)ha.fd;
	ws->npool = 2;
	ws->pstride = first->stride * 4;
	ws->pcur = 0;
	ws->async = 1;
	LOGI("async flip: on");
	return;
off:
	if (flipfd >= 0)
		close(flipfd);
	flipfd = -1;
}

/* the frame in pool[pcur] is submitted: queue its flip, then make the next buffer ready to draw into */
static EGLBoolean async_present(struct wsurf *ws)
{
	ANativeWindowBuffer_t *done = ws->held, *buf = NULL;
	int fence = -1, cur = ws->pcur, *hfd = (int *)&done->handle->data[0], own = *hfd;

	g_Flush();		/* the job's fence is on the dma-buf when this returns (IMPORT_SYNC_FILE) */
	if (ioctl(flipfd, T4FLIP_QUEUE, ws->pool[cur])) {
		LOGE("async flip: queue failed (%d), finishing instead", errno);
		g_Finish();	/* gralloc's post shows it */
	}
	/* post runs inside queueBuffer (FramebufferSurface, no hwcomposer): the handle names the drawn buffer
	 * for that long, then gets its own descriptor back (gralloc closes it when the buffer is freed) */
	*hfd = ws->pool[cur];
	ws->held = NULL;
	int q = ws->win->queueBuffer(ws->win, done, -1);
	*hfd = own;
	if (q) {
		LOGE("async flip: queueBuffer failed");
		return EGL_FALSE;
	}
	if (ws->win->dequeueBuffer(ws->win, &buf, &fence) || !buf) {
		LOGE("async flip: dequeueBuffer failed");
		return EGL_FALSE;
	}
	wait_fence(fence);
	ws->held = buf;
	/* SurfaceFlinger's second framebuffer, the first time it comes */
	if (ws->npool < 3 && buf != done)
		ws->pool[ws->npool++] = dup(buf->handle->data[0]);
	/* round robin = the one shown longest ago: replaced on screen by a frame that is done or nearly */
	int next = (cur + 1) % ws->npool;
	if (ioctl(flipfd, T4FLIP_RETIRE, ws->pool[next]))
		LOGE("async flip: framebuffer %d still in use (%d)", next, errno);
	return bind_pool(ws, next) ? EGL_FALSE : EGL_TRUE;
}

static struct wsurf *wsurfs;
static pthread_mutex_t wlock = PTHREAD_MUTEX_INITIALIZER;

static struct wsurf *wfind(EGLSurface s)
{
	struct wsurf *w;
	pthread_mutex_lock(&wlock);
	for (w = wsurfs; w && w->pb != s; w = w->next)
		;
	pthread_mutex_unlock(&wlock);
	return w;
}

static void wait_fence(int fd)
{
	if (fd < 0)
		return;
	struct pollfd p = { .fd = fd, .events = POLLIN };
	poll(&p, 1, 3000);
	close(fd);
}

/* Copy the pbuffer (RGBA, bottom-up) into a window buffer of the given HAL format (top-down). */
static void store(const uint8_t *src, int w, int h, uint8_t *dst, int stride_px, int fmt)
{
	for (int y = 0; y < h; y++) {
		const uint8_t *s = src + (size_t)(h - 1 - y) * w * 4;
		if (fmt == HAL_PIXEL_FORMAT_RGB_565) {
			uint16_t *d = (uint16_t *)(dst + (size_t)y * stride_px * 2);
			for (int x = 0; x < w; x++, s += 4)
				d[x] = (uint16_t)((s[0] >> 3) << 11 | (s[1] >> 2) << 5 | s[2] >> 3);
		} else if (fmt == HAL_PIXEL_FORMAT_BGRA_8888) {
			uint8_t *d = dst + (size_t)y * stride_px * 4;
			for (int x = 0; x < w; x++, s += 4, d += 4) {
				d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
			}
		} else {	/* RGBA_8888 / RGBX_8888: same byte order as GL_RGBA */
			memcpy(dst + (size_t)y * stride_px * 4, s, (size_t)w * 4);
		}
	}
}

static EGLBoolean present(struct wsurf *ws)
{
	ANativeWindowBuffer_t *buf = NULL;
	int fence = -1, w, h;
	void *vaddr = NULL;

	if (ws->zc == 2) {	/* rendered into the held buffer itself: hand it over, render into the next */
		/* app windows: submit only. Mesa sgx attaches the job's fence to the dma-buf
		 * (IMPORT_SYNC_FILE) and SurfaceFlinger's job waits on it (EXPORT_SYNC_FILE), so the CPU
		 * need not wait (SystemUI spent 30% of a status-bar pull in this glFinish, 2026-12-14).
		 * Framebuffers (kind 3) the CLCD scans directly, outside the fences: finish first. */
		if (ws->async && ws->held)
			return async_present(ws);
		if (ws->kind == 3)
			g_Finish();
		else if (ws->samples > 1 && m_eglT4SwapPbuffer)
			m_eglT4SwapPbuffer(ws->dpy, ws->pb);	/* resolve the MSAA buffer into the window's buffer */
		else
			g_Flush();
		ANativeWindowBuffer_t *done = ws->held;
		ws->held = NULL;
		if (!done || ws->win->queueBuffer(ws->win, done, -1)) {
			LOGE("queueBuffer failed");
			return EGL_FALSE;
		}
		if (ws->win->dequeueBuffer(ws->win, &buf, &fence) || !buf) {
			LOGE("dequeueBuffer failed");
			return EGL_FALSE;
		}
		wait_fence(fence);
		if (!T4H_OK((const native_handle_t *)buf->handle) || buf->handle->data[10] != ws->kind ||
		    buf->width != ws->w || buf->height != ws->h) {
			LOGE("window buffer is not a %dx%d dma-buf (%dx%d)", ws->w, ws->h, buf->width, buf->height);
			ws->win->cancelBuffer(ws->win, buf, -1);
			return EGL_FALSE;
		}
		return bind_held(ws, buf) ? EGL_FALSE : EGL_TRUE;
	}
	if (ws->zc) {	/* the GPU rendered into the scanout itself: finish, then let the fb HAL post it */
		g_Finish();
		if (ws->win->dequeueBuffer(ws->win, &buf, &fence) || !buf) {
			LOGE("dequeueBuffer failed");
			return EGL_FALSE;
		}
		wait_fence(fence);
		return ws->win->queueBuffer(ws->win, buf, -1) ? EGL_FALSE : EGL_TRUE;
	}

	if (ws->win->dequeueBuffer(ws->win, &buf, &fence) || !buf) {
		LOGE("dequeueBuffer failed");
		return EGL_FALSE;
	}
	wait_fence(fence);
	w = ws->w < buf->width ? ws->w : buf->width;
	h = ws->h < buf->height ? ws->h : buf->height;
	{	/* read the window (framebuffer 0), whatever FBO the app has bound */
		GLint fbo = 0, ver = 1;
		m_eglQueryContext(ws->dpy, m_eglGetCurrentContext(), EGL_CONTEXT_CLIENT_VERSION, &ver);
		if (ver >= 2 && g_BindFramebuffer) {
			g_GetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
			if (fbo)
				g_BindFramebuffer(GL_FRAMEBUFFER, 0);
		}
		g_PixelStorei(GL_PACK_ALIGNMENT, 4);
		g_ReadPixels(0, ws->h - h, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ws->tmp);
		if (fbo)
			g_BindFramebuffer(GL_FRAMEBUFFER, fbo);
	}
	if (gralloc && !gralloc->lock(gralloc, buf->handle, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, buf->width,
				      buf->height, &vaddr) && vaddr) {
		/* the readback is bottom-up w x h starting at row (ws->h - h): store() flips it */
		/* gralloc.t4 fbalias buffers are the KMS scanout itself: BGRX bytes, whatever the HAL format */
		const native_handle_t *nh = buf->handle;
		int fbalias = nh && nh->numFds == 1 && nh->numInts >= 10 && nh->data[1] == 0x74346762 && nh->data[10] == 1;
		store(ws->tmp, w, h, vaddr, buf->stride, fbalias ? HAL_PIXEL_FORMAT_BGRA_8888 : buf->format);
		gralloc->unlock(gralloc, buf->handle);
	} else {
		LOGE("gralloc lock failed");
	}
	return ws->win->queueBuffer(ws->win, buf, -1) ? EGL_FALSE : EGL_TRUE;
}

/* ---- configs ----------------------------------------------------------------------------------- */
static int android_format(EGLDisplay d, EGLConfig c)
{
	EGLint r = 0, g = 0, b = 0, a = 0;
	m_eglGetConfigAttrib(d, c, EGL_RED_SIZE, &r); m_eglGetConfigAttrib(d, c, EGL_GREEN_SIZE, &g);
	m_eglGetConfigAttrib(d, c, EGL_BLUE_SIZE, &b); m_eglGetConfigAttrib(d, c, EGL_ALPHA_SIZE, &a);
	if (r == 8 && g == 8 && b == 8)
		return a == 8 ? HAL_PIXEL_FORMAT_RGBA_8888 : HAL_PIXEL_FORMAT_RGBX_8888;
	if (r == 5 && g == 6 && b == 5 && a == 0)
		return HAL_PIXEL_FORMAT_RGB_565;
	return 0;
}

/* Android-side attribute list -> what Mesa's pbuffer configs understand */
static EGLint *fix_attribs(const EGLint *in)
{
	int n = 0;
	while (in && in[n] != EGL_NONE)
		n += 2;
	EGLint *out = calloc(n + 3, sizeof(EGLint)), *o = out;
	int have_type = 0;
	for (int i = 0; in && in[i] != EGL_NONE; i += 2) {
		EGLint k = in[i], v = in[i + 1];
		if (k == EGL_SURFACE_TYPE)
			have_type = 1;
		if (k == EGL_RECORDABLE_ANDROID || k == EGL_FRAMEBUFFER_TARGET_ANDROID || k == EGL_NATIVE_VISUAL_ID)
			continue;
		if (k == EGL_SURFACE_TYPE && v != EGL_DONT_CARE && (v & EGL_WINDOW_BIT))
			v = (v & ~EGL_WINDOW_BIT) | EGL_PBUFFER_BIT;
		*o++ = k; *o++ = v;
	}
	/* EGL_SURFACE_TYPE defaults to EGL_WINDOW_BIT (KK BootAnimation omits it): Mesa has no window configs */
	if (!have_type) {
		*o++ = EGL_SURFACE_TYPE; *o++ = EGL_PBUFFER_BIT;
	}
	*o = EGL_NONE;
	return out;
}

/* ---- EGL API ----------------------------------------------------------------------------------- */
EXPORT EGLint eglGetError(void) { return READY() ? m_eglGetError() : EGL_NOT_INITIALIZED; }
EXPORT EGLDisplay eglGetDisplay(EGLNativeDisplayType d)
{
	if (!READY())
		return EGL_NO_DISPLAY;
	(void)d;	/* surfaceless: Mesa finds the render node itself */
	return m_eglGetDisplay(EGL_DEFAULT_DISPLAY);
}
EXPORT EGLBoolean eglInitialize(EGLDisplay d, EGLint *ma, EGLint *mi)
{
	if (!READY())
		return EGL_FALSE;
	EGLBoolean r = m_eglInitialize(d, ma, mi);
	LOGI("eglInitialize %d: %s / %s", r, m_eglQueryString(d, EGL_VENDOR), m_eglQueryString(d, EGL_VERSION));
	return r;
}
EXPORT EGLBoolean eglTerminate(EGLDisplay d) { return m_eglTerminate(d); }

EXPORT const char *eglQueryString(EGLDisplay d, EGLint name)
{
	static char *ext;
	if (!READY())
		return NULL;
	if (name != EGL_EXTENSIONS)
		return m_eglQueryString(d, name);
	if (!ext) {
		const char *e = m_eglQueryString(d, EGL_EXTENSIONS);
		if (!e)
			return NULL;
		size_t n = strlen(e) + 256;
		char *s = malloc(n), *tok, *save = NULL, *copy = strdup(e);
		s[0] = 0;
		for (tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
			if (!strcmp(tok, "EGL_ANDROID_native_fence_sync") || !strcmp(tok, "EGL_ANDROID_image_native_buffer") ||
			    !strcmp(tok, "EGL_ANDROID_recordable") || !strcmp(tok, "EGL_ANDROID_framebuffer_target"))
				continue;
			strcat(s, tok); strcat(s, " ");
		}
		free(copy);
		if (!strstr(s, "EGL_KHR_image_base "))
			strcat(s, "EGL_KHR_image_base ");
		strcat(s, "EGL_ANDROID_image_native_buffer");
		ext = s;
	}
	return ext;
}

static int cfg_is_msaa(EGLDisplay d, EGLConfig c);
EXPORT EGLBoolean eglGetConfigs(EGLDisplay d, EGLConfig *c, EGLint n, EGLint *num)
{
	EGLConfig all[128];
	EGLint got = 0, k = 0;
	if (!m_eglGetConfigs(d, all, 128, &got))
		return EGL_FALSE;
	for (EGLint i = 0; i < got; i++) {
		if (cfg_is_msaa(d, all[i]))
			continue;	/* see eglChooseConfig: MSAA faults the SGX535 */
		if (c && k < n)
			c[k] = all[i];
		k++;
	}
	if (num)
		*num = c ? (k < n ? k : n) : k;
	return EGL_TRUE;
}
/* 2026-12-15: no multisampled configs for apps. Mesa sgx's MSAA path faults the SGX535 (Flappy Bird's 4x
 * GLSurfaceView config: 60 job faults, then the GPU was marked lost and nothing rendered until a reboot).
 * Requests for samples become requests for none, and MSAA configs are filtered out of every list, so
 * choosers that walk the list (AndEngine) fall back to a single-sample config. */
static int cfg_is_msaa(EGLDisplay d, EGLConfig c)
{
	EGLint s = 0, b = 0;
	m_eglGetConfigAttrib(d, c, EGL_SAMPLES, &s);
	m_eglGetConfigAttrib(d, c, EGL_SAMPLE_BUFFERS, &b);
	if (s > 1 || b > 0)
		return 1;
	/* 2026-12-23: nor depth without stencil. Block Puzzle (cocos2d-x) got D24S0 and its stencil clipping then
	 * painted the mask shapes over the whole board; the D24S8 twin is always in the list and costs the same
	 * (the SGX535 path keeps both on chip, never stored). */
	EGLint z = 0, st = 0;
	m_eglGetConfigAttrib(d, c, EGL_DEPTH_SIZE, &z);
	m_eglGetConfigAttrib(d, c, EGL_STENCIL_SIZE, &st);
	return z > 0 && st == 0;
}

EXPORT EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *attr, EGLConfig *c, EGLint n, EGLint *num)
{
	EGLint *a = fix_attribs(attr);
	for (EGLint *p = a; *p != EGL_NONE; p += 2)
		if (p[0] == EGL_SAMPLES || p[0] == EGL_SAMPLE_BUFFERS)
			p[1] = 0;
	EGLConfig all[128];
	EGLint got = 0, k = 0;
	EGLBoolean r = m_eglChooseConfig(d, a, all, 128, &got);
	free(a);
	if (!r)
		return r;
	for (EGLint i = 0; i < got; i++) {
		if (cfg_is_msaa(d, all[i]))
			continue;
		if (c && k < n)
			c[k] = all[i];
		k++;
	}
	if (num)
		*num = c ? (k < n ? k : n) : k;
	return EGL_TRUE;
}
EXPORT EGLBoolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint attr, EGLint *v)
{
	if (attr == EGL_NATIVE_VISUAL_ID) {
		*v = android_format(d, c);
		return EGL_TRUE;
	}
	if (attr == EGL_RECORDABLE_ANDROID || attr == EGL_FRAMEBUFFER_TARGET_ANDROID) {
		*v = EGL_TRUE;
		return EGL_TRUE;
	}
	EGLBoolean r = m_eglGetConfigAttrib(d, c, attr, v);
	if (r && attr == EGL_SURFACE_TYPE && (*v & EGL_PBUFFER_BIT))
		*v = (*v | EGL_WINDOW_BIT) & ~EGL_SWAP_BEHAVIOR_PRESERVED_BIT;
	return r;
}

EXPORT EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType nw, const EGLint *attr)
{
	ANativeWindow *win = (ANativeWindow *)nw;
	int w = 0, h = 0;
	struct timespec tc0, tc1;
	clock_gettime(CLOCK_MONOTONIC, &tc0);
	(void)attr;
	if (!READY() || !win)
		return EGL_NO_SURFACE;
	win->query(win, NATIVE_WINDOW_WIDTH, &w);
	win->query(win, NATIVE_WINDOW_HEIGHT, &h);
	if (w <= 0 || h <= 0) {
		LOGE("window size %dx%d", w, h);
		return EGL_NO_SURFACE;
	}
	EGLint pa[] = { EGL_WIDTH, w, EGL_HEIGHT, h, EGL_NONE };
	int zc = 0, fb_kind = 0;
	/* 2026-12-15: a config without alpha (GLSurfaceView's default, BootAnimation) has an XRGB visual: an AR24
	 * import mismatches it and Mesa silently renders into a private buffer that is never shown (black screen,
	 * glFlush deferred forever). Import such windows as XR24 (Mesa writes alpha 0xff: opaque, still BGRA bytes). */
	EGLint cfg_alpha = 0, cfg_samples = 0, cfg_depth = 0, cfg_stencil = 0, cfg_id = 0;
	m_eglGetConfigAttrib(d, c, EGL_ALPHA_SIZE, &cfg_alpha);
	m_eglGetConfigAttrib(d, c, EGL_SAMPLES, &cfg_samples);
	m_eglGetConfigAttrib(d, c, EGL_DEPTH_SIZE, &cfg_depth);
	m_eglGetConfigAttrib(d, c, EGL_STENCIL_SIZE, &cfg_stencil);
	m_eglGetConfigAttrib(d, c, EGL_CONFIG_ID, &cfg_id);
	LOGI("window %dx%d config id %d: alpha %d depth %d stencil %d samples %d", w, h, cfg_id, cfg_alpha, cfg_depth,
	     cfg_stencil, cfg_samples);
	const int win_fourcc = cfg_alpha ? AR24 : 0x34325258 /* XR24 */;
	struct timespec tq0, tq1, tq2, tq3;	/* phases: dequeue, import, pbuffer */
	double q_deq = 0, q_imp = 0;
#define TSMS(a, b) (((b).tv_sec - (a).tv_sec) * 1e3 + ((b).tv_nsec - (a).tv_nsec) / 1e6)
	ANativeWindowBuffer_t *first = NULL;
	if (m_eglT4PbufferDmabuf && !getenv("T4_NO_ZEROCOPY")) {
		/* gralloc.t4 hands out framebuffer buffers that alias the KMS scanout (fbalias, handle
		 * int 10): if this window's buffers are those, render straight into the scanout */
		ANativeWindowBuffer_t *probe = NULL;
		int pf = -1;
		if (!win->dequeueBuffer(win, &probe, &pf) && probe) {
			const native_handle_t *nh = probe->handle;
			if (nh && nh->numFds == 1 && nh->numInts >= 10 && nh->data[1] == 0x74346762 &&
			    nh->data[10] == 3 && probe->width == w && probe->height == h && m_eglT4PbufferBind &&
			    m_eglT4PbufferDmabuf(nh->data[0], probe->stride * 4, 0x34325258 /* XR24 */)) {
				/* CMA framebuffers the CLCD scans (t4flip): render into each in turn, keep it */
				wait_fence(pf);
				first = probe;
				zc = 2;
				fb_kind = 3;
				probe = NULL;
			} else if (nh && nh->numFds == 1 && nh->numInts >= 10 && nh->data[1] == 0x74346762 &&
			    nh->data[10] == 1 && probe->width == w && probe->height == h)
				zc = m_eglT4PbufferDmabuf(nh->data[0], probe->stride * 4, 0x34325258 /* XR24 */);
			if (probe)
				win->cancelBuffer(win, probe, pf);
		}
	}
	if (!zc && m_eglT4PbufferDmabuf && m_eglT4PbufferBind && !getenv("T4_NO_ZEROCOPY")) {
		/* phase 3: an app window renders into its own buffers. The SGX535 renders BGRA/BGRX only:
		 * BGRA buffers (SurfaceFlinger samples those in place, phase 2) */
		int pf = -1;
		native_window_set_buffers_format(win, HAL_PIXEL_FORMAT_BGRA_8888);
		native_window_set_buffers_dimensions(win, w, h);
		native_window_set_usage(win, GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE);
		/* (triple buffering tried 2026-12-14: no faster, and HWUI recreates window surfaces on
		 * every resize, so each extra buffer is another 2.4 MB allocation per recreate) */
		clock_gettime(CLOCK_MONOTONIC, &tq0);
		int dq = win->dequeueBuffer(win, &first, &pf);
		if (!dq && first)
			wait_fence(pf);
		clock_gettime(CLOCK_MONOTONIC, &tq1);
		q_deq = TSMS(tq0, tq1);
		if (!dq && first) {
			const native_handle_t *nh = first->handle;
			int imp = T4H_OK(nh) && nh->data[10] == 2 && first->width == w && first->height == h &&
			    first->format == HAL_PIXEL_FORMAT_BGRA_8888 &&
			    m_eglT4PbufferDmabuf(nh->data[0], first->stride * 4, win_fourcc);
			clock_gettime(CLOCK_MONOTONIC, &tq2);
			q_imp = TSMS(tq1, tq2);
			if (imp) {
				zc = 2;
			} else {
				win->cancelBuffer(win, first, -1);
				first = NULL;
				native_window_set_buffers_format(win, 0);	/* back to the window's own */
			}
		} else {
			first = NULL;
		}
	}
	struct timespec tk0, tk1;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &tk0);
	clock_gettime(CLOCK_MONOTONIC, &tq2);
	EGLSurface pb = m_eglCreatePbufferSurface(d, c, pa);
	clock_gettime(CLOCK_MONOTONIC, &tq3);
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &tk1);
	if (zc == 2 && pb == EGL_NO_SURFACE) {
		LOGE("zero-copy window pbuffer failed (0x%x): readback", m_eglGetError());
		m_eglT4PbufferDmabuf(-1, 0, 0);
		win->cancelBuffer(win, first, -1);
		first = NULL;
		native_window_set_buffers_format(win, 0);
		zc = 0;
		pb = m_eglCreatePbufferSurface(d, c, pa);
	}
	if (zc == 1 && pb == EGL_NO_SURFACE) {
		LOGE("zero-copy pbuffer failed (0x%x): falling back to readback", m_eglGetError());
		m_eglT4PbufferDmabuf(-1, 0, 0);
		zc = 0;
		pb = m_eglCreatePbufferSurface(d, c, pa);
	}
	if (pb == EGL_NO_SURFACE) {
		LOGE("pbuffer %dx%d failed: 0x%x", w, h, m_eglGetError());
		return EGL_NO_SURFACE;
	}
	struct wsurf *ws = calloc(1, sizeof(*ws));
	ws->dpy = d; ws->pb = pb; ws->cfg = c; ws->win = win; ws->w = w; ws->h = h; ws->zc = zc;
	ws->samples = cfg_samples;
	ws->tmp = zc ? NULL : malloc((size_t)w * h * 4);
	win->common.incRef(&win->common);
	if (zc == 2) {	/* the creation import is Mesa slot 0 */
		ws->slots[0] = first->handle;
		ws->held = first;
		ws->kind = fb_kind ? fb_kind : 2;
		ws->fourcc = fb_kind == 3 ? 0x34325258 /* XR24 */ : win_fourcc;
		if (fb_kind == 3)
			async_init(ws, first);
	} else if (zc == 0) {
		native_window_set_buffers_dimensions(win, w, h);
		native_window_set_usage(win, GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_HW_TEXTURE);
	}
	pthread_mutex_lock(&wlock);
	ws->next = wsurfs; wsurfs = ws;
	pthread_mutex_unlock(&wlock);
	clock_gettime(CLOCK_MONOTONIC, &tc1);
	LOGI("window surface %dx%d -> pbuffer %p in %.1f ms (dequeue %.1f, import %.1f, pbuffer %.1f [cpu %.1f])%s", w, h, pb,
	     (tc1.tv_sec - tc0.tv_sec) * 1e3 + (tc1.tv_nsec - tc0.tv_nsec) / 1e6, q_deq, q_imp, TSMS(tq2, tq3), TSMS(tk0, tk1),
	     zc == 1 ? " (ZERO-COPY scanout)" : fb_kind == 3 ? " (ZERO-COPY flip framebuffers)" :
	     zc == 2 ? " (ZERO-COPY window)" : " (readback)");
	return pb;
}

EXPORT EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *a)
{
	return m_eglCreatePbufferSurface(d, c, a);
}
EXPORT EGLSurface eglCreatePixmapSurface(EGLDisplay d, EGLConfig c, EGLNativePixmapType p, const EGLint *a)
{
	(void)d; (void)c; (void)p; (void)a;
	return EGL_NO_SURFACE;
}
EXPORT EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface s)
{
	struct wsurf **pp, *ws = NULL;
	pthread_mutex_lock(&wlock);
	for (pp = &wsurfs; *pp; pp = &(*pp)->next)
		if ((*pp)->pb == s) {
			ws = *pp;
			*pp = ws->next;
			break;
		}
	pthread_mutex_unlock(&wlock);
	if (ws) {
		if (ws->held)
			ws->win->cancelBuffer(ws->win, ws->held, -1);
		for (int i = 0; i < ws->npool; i++)
			close(ws->pool[i]);
		ws->win->common.decRef(&ws->win->common);
		free(ws->tmp);
		free(ws);
	}
	return m_eglDestroySurface(d, s);
}
EXPORT EGLBoolean eglQuerySurface(EGLDisplay d, EGLSurface s, EGLint a, EGLint *v)
{
	/* window buffers rotate: never report preserved swaps, or HWUI redraws only the dirty region
	 * into a buffer holding an older frame (flicker) */
	if (a == EGL_SWAP_BEHAVIOR && v && wfind(s)) {
		*v = EGL_BUFFER_DESTROYED;
		return EGL_TRUE;
	}
	return m_eglQuerySurface(d, s, a, v);
}

/* GL_EXTENSIONS without GL_EXT_unpack_subimage: HWUI's font cache uploads glyph rows with
 * GL_UNPACK_ROW_LENGTH when it is there, which Mesa sgx gets wrong (garbled text, 2026-12-13) */
static const GLubyte *(*m_glGetString)(GLenum);
static const GLubyte *t4_glGetString(GLenum name)
{
	static char *ext;
	if (!m_glGetString)
		m_glGetString = (const GLubyte *(*)(GLenum))m_eglGetProcAddress("glGetString");
	if (!m_glGetString)
		return NULL;
	if (name != GL_EXTENSIONS)
		return m_glGetString(name);
	if (!ext) {
		const char *e = (const char *)m_glGetString(GL_EXTENSIONS);
		if (!e)
			return NULL;
		char *o = malloc(strlen(e) + 1), *copy = strdup(e), *save = NULL;
		o[0] = 0;
		for (char *t = strtok_r(copy, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
			if (!strcmp(t, "GL_EXT_unpack_subimage"))
				continue;
			if (o[0])
				strcat(o, " ");
			strcat(o, t);
		}
		free(copy);
		ext = o;
	}
	return (const GLubyte *)ext;
}
EXPORT EGLBoolean eglBindAPI(EGLenum api) { return READY() ? m_eglBindAPI(api) : EGL_FALSE; }
EXPORT EGLenum eglQueryAPI(void) { return m_eglQueryAPI(); }
EXPORT EGLBoolean eglWaitClient(void) { return m_eglWaitClient(); }
EXPORT EGLBoolean eglReleaseThread(void) { return READY() ? m_eglReleaseThread() : EGL_TRUE; }
EXPORT EGLSurface eglCreatePbufferFromClientBuffer(EGLDisplay d, EGLenum t, EGLClientBuffer b, EGLConfig c,
						    const EGLint *a)
{
	return m_eglCreatePbufferFromClientBuffer(d, t, b, c, a);
}
EXPORT EGLBoolean eglSurfaceAttrib(EGLDisplay d, EGLSurface s, EGLint a, EGLint v)
{
	/* window buffers rotate: no preserved swaps (HWUI then redraws whole frames) */
	if (a == EGL_SWAP_BEHAVIOR && v == EGL_BUFFER_PRESERVED && wfind(s))
		return EGL_FALSE;
	return m_eglSurfaceAttrib(d, s, a, v);
}
EXPORT EGLBoolean eglBindTexImage(EGLDisplay d, EGLSurface s, EGLint b) { return m_eglBindTexImage(d, s, b); }
EXPORT EGLBoolean eglReleaseTexImage(EGLDisplay d, EGLSurface s, EGLint b) { return m_eglReleaseTexImage(d, s, b); }
EXPORT EGLBoolean eglSwapInterval(EGLDisplay d, EGLint i) { return m_eglSwapInterval(d, i); }
EXPORT EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *a)
{
	return m_eglCreateContext(d, c, share, a);
}
EXPORT EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext c) { return m_eglDestroyContext(d, c); }
static void flush_deferred(void);
EXPORT EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface dr, EGLSurface rd, EGLContext c)
{
	EGLBoolean r = m_eglMakeCurrent(d, dr, rd, c);
	if (r && c != EGL_NO_CONTEXT)
		flush_deferred();
	return r;
}
EXPORT EGLContext eglGetCurrentContext(void) { return m_eglGetCurrentContext(); }
EXPORT EGLSurface eglGetCurrentSurface(EGLint w) { return m_eglGetCurrentSurface(w); }
EXPORT EGLDisplay eglGetCurrentDisplay(void) { return m_eglGetCurrentDisplay(); }
EXPORT EGLBoolean eglQueryContext(EGLDisplay d, EGLContext c, EGLint a, EGLint *v)
{
	return m_eglQueryContext(d, c, a, v);
}
EXPORT EGLBoolean eglWaitGL(void) { return m_eglWaitGL(); }
EXPORT EGLBoolean eglWaitNative(EGLint e) { return m_eglWaitNative(e); }
EXPORT EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface s)
{
	struct wsurf *ws = wfind(s);
	if (!ws) {
		static int unk;
		if (unk++ < 5)
			LOGE("eglSwapBuffers on surface %p that is not a window this wrapper made (current draw %p)", s,
			     m_eglGetCurrentSurface(EGL_DRAW));
		return m_eglSwapBuffers(d, s);
	}
	{
		static struct wsurf *last; static int nsw;
		if (ws != last) { last = ws; nsw = 0; }
		if (++nsw <= 5 || nsw % 300 == 0)
			LOGI("swap #%d on window %p %dx%d (zc %d kind %d), current draw %p", nsw, (void *)ws, ws->w, ws->h, ws->zc,
			     ws->kind, m_eglGetCurrentSurface(EGL_DRAW));
	}
	/* the pbuffer must be the current draw surface for glReadPixels */
	if (m_eglGetCurrentSurface(EGL_DRAW) != s) {
		LOGE("eglSwapBuffers on a window surface that is not current");
		return EGL_FALSE;
	}
	return present(ws);
}
EXPORT EGLBoolean eglCopyBuffers(EGLDisplay d, EGLSurface s, EGLNativePixmapType p) { return m_eglCopyBuffers(d, s, p); }

/* ---- EGL_NATIVE_BUFFER_ANDROID images ---------------------------------------------------------- */
#define T4IMG_MAGIC 0x54344947	/* 'T4IG' */
struct t4img {
	uint32_t magic;
	EGLDisplay dpy;
	ANativeWindowBuffer_t *nb;
	GLuint tex;		/* texture owned by the image, in the context that first bound it */
	EGLContext ctx;
	EGLImageKHR mimg;	/* Mesa image of tex */
	int w, h;
	uint8_t *tmp;		/* repack buffer when stride != width or format != RGBA */
	uint32_t id;		/* unique, never reused (pointers are) */
	int dmabuf;		/* mimg is a dma-buf import of the buffer itself (no tex, no upload) */
};

/*
 * Skip re-uploads (2026-12-13: SF CPU was ~50% while swiping). KK's SurfaceFlinger rebinds every
 * visible layer's image on every composition. A buffer cannot change while the consumer still holds
 * it as current, so when the same image is bound again to the same texture name in the same context,
 * its texture is already up to date. A new latch binds a different image (another slot) -> upload.
 */
static struct lastbind { EGLContext ctx; GLint name; uint32_t id; } lastb[64];
static uint32_t next_img_id = 1;
static int same_as_last(EGLContext ctx, GLint name, uint32_t id, int record)
{
	int freei = -1;
	for (int i = 0; i < 64; i++) {
		if (lastb[i].ctx == ctx && lastb[i].name == name) {
			if (record)
				lastb[i].id = id;
			return lastb[i].id == id;
		}
		if (freei < 0 && !lastb[i].ctx)
			freei = i;
	}
	if (record) {
		if (freei < 0)
			freei = (int)(id % 64);
		lastb[freei] = (struct lastbind){ ctx, name, id };
	}
	return 0;
}

/* textures of images destroyed while another context was current: deleted when theirs is current */
static struct dtex { EGLContext ctx; GLuint tex; } dtex[256];
static int ndtex;
static pthread_mutex_t dlock = PTHREAD_MUTEX_INITIALIZER;
static void defer_tex(EGLContext ctx, GLuint tex)
{
	pthread_mutex_lock(&dlock);
	if (ndtex < 256)
		dtex[ndtex++] = (struct dtex){ ctx, tex };
	else
		LOGE("deferred texture list full, leaking %u", tex);
	pthread_mutex_unlock(&dlock);
}
static void flush_deferred(void)
{
	EGLContext cur;
	if (!ndtex || (cur = m_eglGetCurrentContext()) == EGL_NO_CONTEXT)
		return;
	pthread_mutex_lock(&dlock);
	for (int i = 0; i < ndtex; ) {
		if (dtex[i].ctx == cur) {
			g_DeleteTextures(1, &dtex[i].tex);
			dtex[i] = dtex[--ndtex];
		} else
			i++;
	}
	pthread_mutex_unlock(&dlock);
}

EXPORT EGLImageKHR eglCreateImageKHR(EGLDisplay d, EGLContext c, EGLenum target, EGLClientBuffer b, const EGLint *a)
{
	if (!READY())
		return EGL_NO_IMAGE_KHR;
	if (target != EGL_NATIVE_BUFFER_ANDROID)
		return m_eglCreateImageKHR ? m_eglCreateImageKHR(d, c, target, b, a) : EGL_NO_IMAGE_KHR;
	ANativeWindowBuffer_t *nb = (ANativeWindowBuffer_t *)b;
	if (!nb || nb->common.magic != ANDROID_NATIVE_BUFFER_MAGIC)
		return EGL_NO_IMAGE_KHR;
	struct t4img *im = calloc(1, sizeof(*im));
	im->magic = T4IMG_MAGIC; im->id = __sync_fetch_and_add(&next_img_id, 1); im->dpy = d; im->nb = nb; im->w = nb->width; im->h = nb->height;
	nb->common.incRef(&nb->common);
	return (EGLImageKHR)im;
}

EXPORT EGLBoolean eglDestroyImageKHR(EGLDisplay d, EGLImageKHR img)
{
	struct t4img *im = img;
	if (!im || im->magic != T4IMG_MAGIC)
		return m_eglDestroyImageKHR ? m_eglDestroyImageKHR(d, img) : EGL_FALSE;
	if (im->mimg)
		m_eglDestroyImageKHR(d, im->mimg);
	if (im->tex) {
		if (m_eglGetCurrentContext() == im->ctx)
			g_DeleteTextures(1, &im->tex);
		else
			defer_tex(im->ctx, im->tex);	/* was leaked: one full-size GPU texture per image */
	}
	im->nb->common.decRef(&im->nb->common);
	im->magic = 0;
	free(im->tmp);
	free(im);
	return EGL_TRUE;
}

/* the buffer's pixels as tightly packed RGBA rows (pointer into the mapping or into im->tmp) */
static const void *image_pixels(struct t4img *im, const uint8_t *map)
{
	const ANativeWindowBuffer_t *nb = im->nb;
	int fmt = nb->format;
	if ((fmt == HAL_PIXEL_FORMAT_RGBA_8888 || fmt == HAL_PIXEL_FORMAT_RGBX_8888) && nb->stride == nb->width)
		return map;
	if (!im->tmp)
		im->tmp = malloc((size_t)im->w * im->h * 4);
	for (int y = 0; y < im->h; y++) {
		uint8_t *d = im->tmp + (size_t)y * im->w * 4;
		if (fmt == HAL_PIXEL_FORMAT_RGB_565) {
			const uint16_t *s = (const uint16_t *)(map + (size_t)y * nb->stride * 2);
			for (int x = 0; x < im->w; x++, d += 4) {
				uint16_t p = s[x];
				d[0] = (p >> 11) << 3; d[1] = ((p >> 5) & 63) << 2; d[2] = (p & 31) << 3; d[3] = 255;
			}
		} else if (fmt == HAL_PIXEL_FORMAT_BGRA_8888) {
			const uint8_t *s = map + (size_t)y * nb->stride * 4;
			for (int x = 0; x < im->w; x++, s += 4, d += 4) {
				d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
			}
		} else {
			memcpy(d, map + (size_t)y * nb->stride * 4, (size_t)im->w * 4);
		}
	}
	return im->tmp;
}

EXPORT void t4_EGLImageTargetTexture2DOES(GLenum target, GLeglImageOES img)
{
	struct t4img *im = img;
	void *map = NULL;
	GLint old = 0;

	if (!READY())
		return;
	if (!im || im->magic != T4IMG_MAGIC) {
		m_glEGLImageTargetTexture2DOES(target, img);
		return;
	}
	/* phase 2 (zero-copy layers): gralloc.t4 dma-buf buffers (handle int 10 == 2) are sampled in place */
	{
		const native_handle_t *nh = im->nb->handle;
		if (!im->mimg && !im->tex && nh && nh->numFds == 1 && nh->numInts >= 10 &&
		    nh->data[1] == 0x74346762 && nh->data[10] == 2) {
			int fourcc = 0;
			switch (im->nb->format) {
			case HAL_PIXEL_FORMAT_RGBA_8888: fourcc = 0x34324241; break;	/* AB24 */
			case HAL_PIXEL_FORMAT_RGBX_8888: fourcc = 0x34324258; break;	/* XB24 */
			case HAL_PIXEL_FORMAT_BGRA_8888: fourcc = 0x34325241; break;	/* AR24 */
			}
			if (fourcc) {
				EGLint at[] = { EGL_WIDTH, im->w, EGL_HEIGHT, im->h, EGL_LINUX_DRM_FOURCC_EXT, fourcc,
						EGL_DMA_BUF_PLANE0_FD_EXT, nh->data[0], EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
						EGL_DMA_BUF_PLANE0_PITCH_EXT, im->nb->stride * 4, EGL_NONE };
				im->mimg = m_eglCreateImageKHR(im->dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, at);
				if (im->mimg == EGL_NO_IMAGE_KHR) {
					LOGE("image: dma-buf import %dx%d failed (0x%x): upload path", im->w, im->h,
					     m_eglGetError());
					im->mimg = NULL;
				} else {
					im->dmabuf = 1;
				}
			}
		}
		if (im->dmabuf) {
			/* a CPU-drawn buffer (gralloc usage int 7 has SW_WRITE) newly latched: its pixels are
			 * in the producer's CPU caches -> one flush before the GPU reads it. GPU-drawn ones
			 * (HWUI windows) never need it. */
			if ((nh->data[7] & GRALLOC_USAGE_SW_WRITE_MASK) && m_eglT4ImageChanged) {
				GLint tn = 0;
				g_GetIntegerv(target == GL_TEXTURE_EXTERNAL_OES ? GL_TEXTURE_BINDING_EXTERNAL_OES
										 : GL_TEXTURE_BINDING_2D, &tn);
				EGLContext cx = m_eglGetCurrentContext();
				if (!same_as_last(cx, tn, im->id, 0)) {
					m_eglT4ImageChanged(im->dpy, im->mimg);
					same_as_last(cx, tn, im->id, 1);
				}
			}
			m_glEGLImageTargetTexture2DOES(target, im->mimg);	/* no lock, no upload */
			return;
		}
	}
	GLint tname = 0;
	g_GetIntegerv(target == GL_TEXTURE_EXTERNAL_OES ? GL_TEXTURE_BINDING_EXTERNAL_OES : GL_TEXTURE_BINDING_2D, &tname);
	if (im->tex && im->mimg && im->ctx == m_eglGetCurrentContext() &&
	    same_as_last(im->ctx, tname, im->id, 0)) {
		m_glEGLImageTargetTexture2DOES(target, im->mimg);	/* unchanged: no upload */
		return;
	}
	if (!gralloc || gralloc->lock(gralloc, im->nb->handle, GRALLOC_USAGE_SW_READ_OFTEN, 0, 0, im->w, im->h, &map) ||
	    !map) {
		LOGE("image: gralloc lock failed");
		return;
	}
	flush_deferred();
	g_GetIntegerv(GL_TEXTURE_BINDING_2D, &old);
	if (!im->tex) {
		im->ctx = m_eglGetCurrentContext();
		g_GenTextures(1, &im->tex);
		g_BindTexture(GL_TEXTURE_2D, im->tex);
		g_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		g_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		g_PixelStorei(GL_UNPACK_ALIGNMENT, 4);
		g_TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, im->w, im->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, image_pixels(im, map));
	} else {
		g_BindTexture(GL_TEXTURE_2D, im->tex);
		g_PixelStorei(GL_UNPACK_ALIGNMENT, 4);
		g_TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, im->w, im->h, GL_RGBA, GL_UNSIGNED_BYTE, image_pixels(im, map));
	}
	gralloc->unlock(gralloc, im->nb->handle);
	g_BindTexture(GL_TEXTURE_2D, old);
	if (!im->mimg) {
		im->mimg = m_eglCreateImageKHR(im->dpy, im->ctx, EGL_GL_TEXTURE_2D_KHR,
					       (EGLClientBuffer)(uintptr_t)im->tex, NULL);
		if (im->mimg == EGL_NO_IMAGE_KHR) {
			LOGE("image: Mesa EGLImage of texture %u failed: 0x%x", im->tex, m_eglGetError());
			im->mimg = NULL;
			return;
		}
	}
	m_glEGLImageTargetTexture2DOES(target, im->mimg);
	same_as_last(im->ctx, tname, im->id, 1);
}

EXPORT void t4_EGLImageTargetRenderbufferStorageOES(GLenum target, GLeglImageOES img)
{
	struct t4img *im = img;
	if (!READY())
		return;
	if (im && im->magic == T4IMG_MAGIC) {
		LOGE("renderbuffer from an Android native buffer: not supported");
		return;
	}
	m_glEGLImageTargetRenderbufferStorageOES(target, img);
}

/* ---- sync: Mesa's KHR_fence_sync / wait_sync, passed through ----------------------------------- */
#define PASS(ret, name, proto, args, fail)                                       \
	EXPORT ret name proto                                                    \
	{                                                                        \
		static ret(*fp_) proto;                                          \
		if (!READY())                                                    \
			return fail;                                             \
		if (!fp_)                                                        \
			fp_ = (ret(*) proto)mesa_sym(#name);                     \
		return fp_ ? fp_ args : fail;                                    \
	}
PASS(EGLSyncKHR, eglCreateSyncKHR, (EGLDisplay d, EGLenum t, const EGLint *a), (d, t, a), EGL_NO_SYNC_KHR)
PASS(EGLBoolean, eglDestroySyncKHR, (EGLDisplay d, EGLSyncKHR s), (d, s), EGL_FALSE)
PASS(EGLint, eglClientWaitSyncKHR, (EGLDisplay d, EGLSyncKHR s, EGLint f, EGLTimeKHR t), (d, s, f, t), EGL_FALSE)
PASS(EGLBoolean, eglGetSyncAttribKHR, (EGLDisplay d, EGLSyncKHR s, EGLint a, EGLint *v), (d, s, a, v), EGL_FALSE)
PASS(EGLint, eglWaitSyncKHR, (EGLDisplay d, EGLSyncKHR s, EGLint f), (d, s, f), EGL_FALSE)

EXPORT __eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *n)
{
	if (!READY() || !n)
		return NULL;
#define OWN(name, fn) if (!strcmp(n, name)) return (__eglMustCastToProperFunctionPointerType)fn
	OWN("eglCreateImageKHR", eglCreateImageKHR);
	OWN("eglDestroyImageKHR", eglDestroyImageKHR);
	OWN("glEGLImageTargetTexture2DOES", t4_EGLImageTargetTexture2DOES);
	OWN("glEGLImageTargetRenderbufferStorageOES", t4_EGLImageTargetRenderbufferStorageOES);
	OWN("eglCreateSyncKHR", eglCreateSyncKHR);
	OWN("eglDestroySyncKHR", eglDestroySyncKHR);
	OWN("eglClientWaitSyncKHR", eglClientWaitSyncKHR);
	OWN("eglGetSyncAttribKHR", eglGetSyncAttribKHR);
	OWN("eglWaitSyncKHR", eglWaitSyncKHR);
	OWN("glGetString", t4_glGetString);
#undef OWN
	if (!strcmp(n, "eglDupNativeFenceFDANDROID") || !strcmp(n, "eglPresentationTimeANDROID"))
		return NULL;
	return m_eglGetProcAddress(n);
}
