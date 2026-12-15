/* alphatest: can the SGX535 path write alpha = 0? (SurfaceView hole punch: HWUI clears its window to transparent
 * where a SurfaceView shows through.) RGBA8888 pbuffer with alpha. A: glClear(0,0,0,0). B: opaque fill then a quad
 * with blend GL_ZERO, GL_ONE_MINUS_SRC_ALPHA (SkXfermode kClear) and alpha 1. C: blend off, write (0,0,0,0). */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
static void px(const char *w, const char *want) { unsigned char o[4]; glFinish(); glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, o); printf("%-44s rgba %02x%02x%02x%02x (want %s)\n", w, o[0], o[1], o[2], o[3], want); }
int main(void) {
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_STENCIL_SIZE, 8, EGL_NONE };
	EGLConfig cf; EGLint n = 0, as = 0; eglChooseConfig(d, at, &cf, 1, &n); eglGetConfigAttrib(d, cf, EGL_ALPHA_SIZE, &as);
	EGLint pa[] = { EGL_WIDTH, 32, EGL_HEIGHT, 32, EGL_NONE }; EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE }; EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, ca); eglMakeCurrent(d, s, s, x);
	printf("config alpha %d\n", as);
	glViewport(0, 0, 32, 32);
	glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT); px("A glClear(0,0,0,0)", "00000000");
	GLuint p = glCreateProgram(), vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
	const char *a = "attribute vec2 q; void main(){ gl_Position = vec4(q,0.,1.); }", *b = "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }";
	glShaderSource(vs, 1, &a, 0); glCompileShader(vs); glShaderSource(fs, 1, &b, 0); glCompileShader(fs);
	glAttachShader(p, vs); glAttachShader(p, fs); glBindAttribLocation(p, 0, "q"); glLinkProgram(p); glUseProgram(p);
	GLint uc = glGetUniformLocation(p, "c"); float v[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, v); glEnableVertexAttribArray(0);
	glClearColor(0.2f, 0.4f, 0.6f, 1); glClear(GL_COLOR_BUFFER_BIT); px("  opaque fill", "336699ff");
	glEnable(GL_BLEND); glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA); glUniform4f(uc, 0, 0, 0, 1);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); px("B kClear blend (ZERO, 1-SRC_ALPHA)", "00000000");
	glDisable(GL_BLEND); glClear(GL_COLOR_BUFFER_BIT); glUniform4f(uc, 0, 0, 0, 0);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); px("C blend off, write (0,0,0,0)", "00000000");
	glUniform4f(uc, 1, 0, 0, 0.5f); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); px("D blend off, write (1,0,0,0.5)", "ff000080");
	return 0;
}
