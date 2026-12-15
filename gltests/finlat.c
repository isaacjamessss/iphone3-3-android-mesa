/* finlat [N] [W H]: GPU round-trip latency: N x (clear + small draw into a WxH pbuffer + glFinish), timed.
 * ~1 ms per iteration = completion interrupt works; ~10-20 ms = waits fall back to the 1-tick (HZ=100) poll. */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(int c, char **v) {
	int N = c > 1 ? atoi(v[1]) : 50, W = c > 3 ? atoi(v[2]) : 64, H = c > 3 ? atoi(v[3]) : 64;
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cf; EGLint n = 0; eglChooseConfig(d, at, &cf, 1, &n);
	if (!n) { printf("no config\n"); return 1; }
	EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, ca); eglMakeCurrent(d, s, s, x);
	GLuint p = glCreateProgram(), vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
	const char *a = "attribute vec2 q; void main(){ gl_Position = vec4(q,0.,1.); }", *b = "precision mediump float; void main(){ gl_FragColor = vec4(0.,1.,0.,1.); }";
	glShaderSource(vs, 1, &a, 0); glCompileShader(vs); glShaderSource(fs, 1, &b, 0); glCompileShader(fs);
	glAttachShader(p, vs); glAttachShader(p, fs); glBindAttribLocation(p, 0, "q"); glLinkProgram(p); glUseProgram(p);
	float t[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	glViewport(0, 0, W, H); glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, t); glEnableVertexAttribArray(0);
	double mn = 1e9, mx = 0, sum = 0; int hist[8] = {0};
	for (int i = 0; i < N + 3; i++) {
		double t0 = now();
		glClearColor(i & 1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glFinish();
		double dt = now() - t0;
		if (i < 3) continue;	/* warm-up */
		sum += dt; if (dt < mn) mn = dt; if (dt > mx) mx = dt;
		int b = dt < 2 ? 0 : dt < 5 ? 1 : dt < 9 ? 2 : dt < 12 ? 3 : dt < 21 ? 4 : dt < 31 ? 5 : dt < 50 ? 6 : 7;
		hist[b]++;
	}
	printf("finlat %dx%d N=%d: avg %.2f ms min %.2f max %.2f\n", W, H, N, sum / N, mn, mx);
	printf("  <2:%d  2-5:%d  5-9:%d  9-12:%d  12-21:%d  21-31:%d  31-50:%d  >50:%d (ms)\n", hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7]);
	return 0;
}
