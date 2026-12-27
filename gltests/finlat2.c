/* finlat2 N W H K CLEAR: N renders of (optional clear + K full-target opaque quads) into a WxH pbuffer, glFinish each.
 * Splits a render's cost: fixed, per-output-pixel (clear/tile store) and per-shaded-pixel (each quad). */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(int c, char **v) {
	int N = c > 1 ? atoi(v[1]) : 50, W = c > 2 ? atoi(v[2]) : 640, H = c > 3 ? atoi(v[3]) : 960;
	int K = c > 4 ? atoi(v[4]) : 1, CL = c > 5 ? atoi(v[5]) : 1;
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cf; EGLint n = 0; eglChooseConfig(d, at, &cf, 1, &n);
	if (!n) { printf("no config\n"); return 1; }
	EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, ca); eglMakeCurrent(d, s, s, x);
	GLuint p = glCreateProgram(), vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
	const char *a = "attribute vec2 q; void main(){ gl_Position = vec4(q,0.,1.); }", *b = "precision mediump float; uniform vec4 k; void main(){ gl_FragColor = k; }";
	glShaderSource(vs, 1, &a, 0); glCompileShader(vs); glShaderSource(fs, 1, &b, 0); glCompileShader(fs);
	glAttachShader(p, vs); glAttachShader(p, fs); glBindAttribLocation(p, 0, "q"); glLinkProgram(p); glUseProgram(p);
	GLint uk = glGetUniformLocation(p, "k");
	float t[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	glViewport(0, 0, W, H); glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, t); glEnableVertexAttribArray(0);
	double sum = 0, mn = 1e9;
	for (int i = 0; i < N + 3; i++) {
		double t0 = now();
		if (CL) { glClearColor(i & 1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
		for (int k = 0; k < K; k++) { glUniform4f(uk, k * 0.1f, i & 1, 0.5f, 1); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); }
		glFinish();
		double dt = now() - t0;
		if (i < 3) continue;
		sum += dt; if (dt < mn) mn = dt;
	}
	printf("%dx%d clear %d quads %d: avg %.2f ms min %.2f\n", W, H, CL, K, sum / N, mn);
	return 0;
}
