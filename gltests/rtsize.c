/* rtsize W H: clear + draw a triangle into a W x H pbuffer, glFinish, read a pixel */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v) {
	int W = atoi(v[1]), H = atoi(v[2]), dep = c > 3 ? atoi(v[3]) : 0, sten = c > 4 ? atoi(v[4]) : 0, ms = c > 5 ? atoi(v[5]) : 0, es = c > 6 ? atoi(v[6]) : 2;
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8,
		EGL_DEPTH_SIZE, dep, EGL_STENCIL_SIZE, sten, EGL_SAMPLE_BUFFERS, ms ? 1 : 0, EGL_SAMPLES, ms, EGL_NONE };
	EGLConfig cf; EGLint n = 0; eglChooseConfig(d, at, &cf, 1, &n);
	if (!n) { printf("no config d%d s%d ms%d\n", dep, sten, ms); return 0; }
	EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, ca); eglMakeCurrent(d, s, s, x);
	GLuint p = glCreateProgram(), vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
	const char *a = "attribute vec2 q; void main(){ gl_Position = vec4(q,0.,1.); }", *b = "precision mediump float; void main(){ gl_FragColor = vec4(0.,1.,0.,1.); }";
	glShaderSource(vs, 1, &a, 0); glCompileShader(vs); glShaderSource(fs, 1, &b, 0); glCompileShader(fs);
	glAttachShader(p, vs); glAttachShader(p, fs); glBindAttribLocation(p, 0, "q"); glLinkProgram(p); glUseProgram(p);
	float t[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	glViewport(0, 0, W, H); glClearColor(1, 0, 0, 1);
	if (dep) glEnable(GL_DEPTH_TEST);
	for (int i = 0; i < 3; i++) { glClear(GL_COLOR_BUFFER_BIT | (dep ? GL_DEPTH_BUFFER_BIT : 0) | (sten ? GL_STENCIL_BUFFER_BIT : 0)); glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, t); glEnableVertexAttribArray(0); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glFinish(); }
	unsigned char o[4]; glReadPixels(W / 2, H - 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, o);
	printf("d%d s%d ms%d %dx%d: top pixel %02x%02x%02x (want 00ff00) err 0x%x\n", dep, sten, ms, W, H, o[0], o[1], o[2], glGetError());
	return 0;
}
