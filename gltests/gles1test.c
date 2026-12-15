/* gles1test: GLES 1 paths the KitKat boot animation uses. A: glClear. B: textured quad via glDrawArrays.
 * C: glDrawTexiOES with GL_TEXTURE_CROP_RECT_OES (what BootAnimation::movie() draws frames with). Reads back. */
#include <EGL/egl.h>
#include <GLES/gl.h>
#include <GLES/glext.h>
void glDrawTexiOES(GLint, GLint, GLint, GLint, GLint);
#include <stdio.h>
#include <string.h>
static void px(const char *what) {
	unsigned char o[4]; glFinish(); glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, o);
	printf("%-40s centre %02x%02x%02x  err 0x%x\n", what, o[0], o[1], o[2], glGetError());
}
int main(void) {
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT, EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cf; EGLint n = 0; eglChooseConfig(d, at, &cf, 1, &n);
	if (!n) { printf("no GLES1 config\n"); return 1; }
	EGLint pa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE };
	EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, ca);
	if (!eglMakeCurrent(d, s, s, x)) { printf("makecurrent failed 0x%x\n", eglGetError()); return 1; }
	printf("GL_VERSION %s\nEXT has draw_texture: %s\n", glGetString(GL_VERSION),
	       strstr((const char *)glGetString(GL_EXTENSIONS), "GL_OES_draw_texture") ? "yes" : "NO");
	glViewport(0, 0, 64, 64);
	glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT); px("A glClear blue");
	static unsigned char tex[16 * 16 * 4];
	for (int i = 0; i < 16 * 16; i++) { tex[i * 4] = 255; tex[i * 4 + 1] = 0; tex[i * 4 + 2] = 0; tex[i * 4 + 3] = 255; }
	GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
	glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameterx(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
	glEnable(GL_TEXTURE_2D); glTexEnvx(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	GLfloat v[] = { -1, -1, 1, -1, -1, 1, 1, 1 }, tc[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
	glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, v); glTexCoordPointer(2, GL_FLOAT, 0, tc);
	glClear(GL_COLOR_BUFFER_BIT); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); px("B textured quad (want ff0000)");
	glDisableClientState(GL_VERTEX_ARRAY); glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	for (int i = 0; i < 16 * 16; i++) { tex[i * 4] = 0; tex[i * 4 + 1] = 255; tex[i * 4 + 2] = 0; }
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
	GLint crop[4] = { 0, 16, 16, -16 };	/* BootAnimation: crop {0, h, w, -h} */
	glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, crop);
	glClear(GL_COLOR_BUFFER_BIT); glDrawTexiOES(0, 0, 0, 64, 64); px("C glDrawTexiOES (want 00ff00)");
	/* D: opaque PNG frames -> RGB565 (BootAnimation initTexture kRGB_565_Config) */
	static unsigned short t565[16 * 16];
	for (int i = 0; i < 16 * 16; i++) t565[i] = 0xF800;	/* red */
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, t565);
	glClear(GL_COLOR_BUFFER_BIT); glDrawTexiOES(0, 0, 0, 64, 64); px("D RGB565 drawTex (want ff0000)");
	/* E: allocate (NULL) then sub-upload, RGB565 */
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 0);
	for (int i = 0; i < 16 * 16; i++) t565[i] = 0x07E0;	/* green */
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, t565);
	glClear(GL_COLOR_BUFFER_BIT); glDrawTexiOES(0, 0, 0, 64, 64); px("E RGB565 NULL+SubImage (want 00ff00)");
	/* F: RGBA8888 NULL + SubImage, 512x256 like the Nexus S frames */
	static unsigned char big[512 * 256 * 4];
	for (int i = 0; i < 512 * 256; i++) { big[i * 4] = 0; big[i * 4 + 1] = 0; big[i * 4 + 2] = 255; big[i * 4 + 3] = 255; }
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 512, 256, GL_RGBA, GL_UNSIGNED_BYTE, big);
	GLint crop2[4] = { 0, 256, 512, -256 };
	glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, crop2);
	glClear(GL_COLOR_BUFFER_BIT); glDrawTexiOES(0, 0, 0, 64, 64); px("F 512x256 RGBA sub (want 0000ff)");
	/* G: 512x256 RGB565 direct */
	static unsigned short big565[512 * 256];
	for (int i = 0; i < 512 * 256; i++) big565[i] = 0xFFE0;	/* yellow */
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 512, 256, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, big565);
	glClear(GL_COLOR_BUFFER_BIT); glDrawTexiOES(0, 0, 0, 64, 64); px("G 512x256 RGB565 (want ffff00)");
	glDisable(GL_TEXTURE_2D);
	return 0;
}
