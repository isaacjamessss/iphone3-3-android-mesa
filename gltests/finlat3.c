/* finlat3 N W H K MODE: N renders (clear + K full-coverage flat-colour quads) into a WxH pbuffer, glFinish each.
 * MODE 0: K stacked opaque quads, no depth          (what finlat2 measured: linear in K)
 * MODE 1: K stacked opaque quads, depth buffer + GL_LESS, back-to-front (each nearer: all visible in turn)
 * MODE 2: K stacked opaque quads, depth buffer + GL_LESS, front-to-back (only the first is visible)
 * MODE 3: K disjoint strips covering the target once (per-object vs per-pixel cost)
 * MODE 4: K stacked quads with blending (GL_ONE, GL_ONE_MINUS_SRC_ALPHA): the UI/compositor case */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(int c, char **v) {
	int N = c > 1 ? atoi(v[1]) : 40, W = c > 2 ? atoi(v[2]) : 640, H = c > 3 ? atoi(v[3]) : 960;
	int K = c > 4 ? atoi(v[4]) : 4, M = c > 5 ? atoi(v[5]) : 0;
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8,
			EGL_DEPTH_SIZE, (M == 1 || M == 2) ? 16 : 0, EGL_NONE };
	EGLConfig cf; EGLint n = 0; eglChooseConfig(d, at, &cf, 1, &n);
	if (!n) { printf("no config\n"); return 1; }
	EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, ca); eglMakeCurrent(d, s, s, x);
	GLuint p = glCreateProgram(), vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
	const char *a = "attribute vec2 q; uniform vec2 zy; uniform float z; void main(){ gl_Position = vec4(q.x, zy.x + (q.y*0.5+0.5)*zy.y, z, 1.); }";
	const char *b = "precision mediump float; uniform vec4 k; void main(){ gl_FragColor = k; }";
	glShaderSource(vs, 1, &a, 0); glCompileShader(vs); glShaderSource(fs, 1, &b, 0); glCompileShader(fs);
	glAttachShader(p, vs); glAttachShader(p, fs); glBindAttribLocation(p, 0, "q"); glLinkProgram(p); glUseProgram(p);
	GLint uk = glGetUniformLocation(p, "k"), uzy = glGetUniformLocation(p, "zy"), uz = glGetUniformLocation(p, "z");
	float t[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	glViewport(0, 0, W, H); glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, t); glEnableVertexAttribArray(0);
	if (M == 1 || M == 2) { glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS); }
	if (M == 4) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); }
	double sum = 0, mn = 1e9;
	for (int i = 0; i < N + 3; i++) {
		double t0 = now();
		glClearColor(0, 0, 0, 1); glClearDepthf(1); glClear(GL_COLOR_BUFFER_BIT | ((M == 1 || M == 2) ? GL_DEPTH_BUFFER_BIT : 0));
		for (int k = 0; k < K; k++) {
			float z = M == 1 ? 0.9f - k * 0.1f : M == 2 ? -0.9f + k * 0.1f : 0;
			if (M == 3) glUniform2f(uzy, -1 + 2.0f * k / K, 2.0f / K); else glUniform2f(uzy, -1, 2);
			glUniform1f(uz, z); glUniform4f(uk, k * 0.1f, i & 1, 0.5f, M == 4 ? 0.5f : 1);
			glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		}
		glFinish();
		double dt = now() - t0;
		if (i < 3) continue;
		sum += dt; if (dt < mn) mn = dt;
	}
	printf("%dx%d mode %d quads %d: avg %.2f ms min %.2f\n", W, H, M, K, sum / N, mn);
	return 0;
}
