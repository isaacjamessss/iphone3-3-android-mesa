/* gles1boot: replicate KitKat BootAnimation::movie() GL state on a 640x960 pbuffer, one 512x256 RGBA frame,
 * then bisect: each variant toggles one of its states. Prints the pixel at the frame centre. */
#include <EGL/egl.h>
#include <GLES/gl.h>
#include <GLES/glext.h>
#include <stdio.h>
#include <stdlib.h>
void glDrawTexiOES(GLint, GLint, GLint, GLint, GLint);
static unsigned char fr[512 * 256 * 4];
static void run(const char *name, int flat, int dither_off, int linear, int setparams_on0, int scissorclear) {
	glViewport(0, 0, 640, 960);
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	if (flat) glShadeModel(GL_FLAT); else glShadeModel(GL_SMOOTH);
	if (dither_off) glDisable(GL_DITHER); else glEnable(GL_DITHER);
	glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND);
	glBindTexture(GL_TEXTURE_2D, 0);
	glEnable(GL_TEXTURE_2D);
	glTexEnvx(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	if (setparams_on0) {
		glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT); glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
		glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	}
	GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
	GLint f = linear ? GL_LINEAR : GL_NEAREST;
	glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f); glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, fr);
	GLint crop[4] = { 0, 256, 512, -256 }; glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, crop);
	int xc = (640 - 512) / 2, yc = (960 - 256) / 2;
	if (scissorclear) { glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 640, yc); glClear(GL_COLOR_BUFFER_BIT); glDisable(GL_SCISSOR_TEST); }
	glDrawTexiOES(xc, yc, 0, 512, 256);
	glFinish();
	unsigned char o[4]; glReadPixels(320, 480, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, o);
	printf("%-34s centre %02x%02x%02x (want 20c040)  err 0x%x\n", name, o[0], o[1], o[2], glGetError());
	glDeleteTextures(1, &t);
}
int main(void) {
	for (int i = 0; i < 512 * 256; i++) { fr[i * 4] = 0x20; fr[i * 4 + 1] = 0xc0; fr[i * 4 + 2] = 0x40; fr[i * 4 + 3] = 255; }
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 5, EGL_GREEN_SIZE, 6, EGL_BLUE_SIZE, 5, EGL_ALPHA_SIZE, 0, EGL_DEPTH_SIZE, 16, EGL_NONE };
	EGLint rs=0,gs=0,bs=0,as=0,ds=0;
	EGLConfig cf; EGLint n = 0; eglChooseConfig(d, at, &cf, 1, &n);
	eglGetConfigAttrib(d, cf, EGL_RED_SIZE, &rs); eglGetConfigAttrib(d, cf, EGL_GREEN_SIZE, &gs); eglGetConfigAttrib(d, cf, EGL_BLUE_SIZE, &bs); eglGetConfigAttrib(d, cf, EGL_ALPHA_SIZE, &as); eglGetConfigAttrib(d, cf, EGL_DEPTH_SIZE, &ds);
	printf("config: %d configs, chose R%d G%d B%d A%d D%d\n", n, rs, gs, bs, as, ds);
	EGLint pa[] = { EGL_WIDTH, 640, EGL_HEIGHT, 960, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, NULL);	/* BootAnimation: no attribs = GLES 1 */
	if (!eglMakeCurrent(d, s, s, x)) { printf("makecurrent 0x%x\n", eglGetError()); return 1; }
	run("baseline (nearest, smooth)", 0, 0, 0, 0, 0);
	run("+ flat shading", 1, 0, 0, 0, 0);
	run("+ dither off", 0, 1, 0, 0, 0);
	run("+ linear", 0, 0, 1, 0, 0);
	run("+ params on texture 0", 0, 0, 0, 1, 0);
	run("+ scissor clear", 0, 0, 0, 0, 1);
	run("ALL (= BootAnimation)", 1, 1, 1, 1, 1);
	/* the real movie(): 4 scissored clears around the frame (clearReg), then drawTex, several frames */
	{
		int W = 640, H = 960, aw = 512, ah = 256, xc = (W - aw) / 2, yc = (H - ah) / 2;
		int rects[4][4] = { {0, 0, W, yc}, {0, yc + ah, W, H - yc - ah}, {0, yc, xc, ah}, {xc + aw, yc, W - xc - aw, ah} };
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, fr);
		GLint crop[4] = { 0, 256, 512, -256 }; glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, crop);
		for (int f = 0; f < 3; f++) {
			glEnable(GL_SCISSOR_TEST);
			for (int r = 0; r < 4; r++) { glScissor(rects[r][0], H - (rects[r][1] + rects[r][3]), rects[r][2], rects[r][3]); glClear(GL_COLOR_BUFFER_BIT); }
			glDisable(GL_SCISSOR_TEST);
			glDrawTexiOES(xc, H - (yc + ah), 0, aw, ah);
			glFinish();
			unsigned char o[4], e[4]; glReadPixels(320, 480, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, o); glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, e);
			printf("movie frame %d: centre %02x%02x%02x (want 20c040), corner %02x%02x%02x (want 000000) err 0x%x\n", f, o[0], o[1], o[2], e[0], e[1], e[2], glGetError());
		}
	}
	return 0;
}
