/*
 * libGLESv2_t4sgx.so / libGLESv1_CM_t4sgx.so: Android's loader takes every GL entry point it cannot
 * dlsym here from libEGL_t4sgx's eglGetProcAddress (= Mesa's dispatch stubs), so these libraries
 * only carry the EGLImage binders, which must go through libEGL_t4sgx (Android native buffers).
 */
#include <dlfcn.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#define EXPORT __attribute__((visibility("default")))

static void *egl_sym(const char *n)
{
	static void *h;
	if (!h)
		h = dlopen("/system/lib/egl/libEGL_t4sgx.so", RTLD_NOW | RTLD_NOLOAD);
	if (!h)
		h = dlopen("/system/lib/egl/libEGL_t4sgx.so", RTLD_NOW);
	return h ? dlsym(h, n) : 0;
}

EXPORT void glEGLImageTargetTexture2DOES(GLenum target, GLeglImageOES image)
{
	static void (*f)(GLenum, GLeglImageOES);
	if (!f)
		f = (void (*)(GLenum, GLeglImageOES))egl_sym("t4_EGLImageTargetTexture2DOES");
	if (f)
		f(target, image);
}

EXPORT void glEGLImageTargetRenderbufferStorageOES(GLenum target, GLeglImageOES image)
{
	static void (*f)(GLenum, GLeglImageOES);
	if (!f)
		f = (void (*)(GLenum, GLeglImageOES))egl_sym("t4_EGLImageTargetRenderbufferStorageOES");
	if (f)
		f(target, image);
}
