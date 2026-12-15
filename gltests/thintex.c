/* thintex: thin textures (gradient-cache shapes: Nx1, Nx2, 1xN, ...) drawn stretched over a pbuffer, read back.
 * A horizontal ramp R = x, G = 255 - x per texel row 0, B = 0x40 + 0x80 * row (row 1 differs). Prints mismatches. */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int test(int tw, int th, int filt) {
	const int W = 64, H = 32;
	unsigned char *t = malloc(tw * th * 4);
	for (int y = 0; y < th; y++)
		for (int x = 0; x < tw; x++) {
			unsigned char *p = t + (y * tw + x) * 4;
			p[0] = (unsigned char)(x * 255 / (tw > 1 ? tw - 1 : 1)); p[1] = 255 - p[0]; p[2] = 0x40 + 0x80 * (y & 1); p[3] = 255;
		}
	GLuint tex; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glFinish();
	unsigned char *o = malloc(W * H * 4); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, o);
	int bad = 0, first = -1;
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			/* nearest texel the pixel centre maps to */
			int tx = (int)((x + 0.5) * tw / W), ty = (int)((y + 0.5) * th / H);
			unsigned char *e = t + (ty * tw + tx) * 4, *g = o + (y * W + x) * 4;
			int tol = filt == GL_NEAREST ? 2 : 40;
			if (abs(e[0] - g[0]) > tol || abs(e[1] - g[1]) > tol || abs(e[2] - g[2]) > (filt == GL_NEAREST ? 2 : 130)) { bad++; if (first < 0) first = y * W + x; }
		}
	printf("%4dx%-4d %s: %s", tw, th, filt == GL_NEAREST ? "nearest" : "linear ", bad ? "BAD" : "ok");
	if (bad) { int x = first % W, y = first / W; unsigned char *g = o + first * 4;
		printf("  %d/%d px wrong, first (%d,%d) got %02x%02x%02x", bad, W * H, x, y, g[0], g[1], g[2]); }
	printf("\n");
	glDeleteTextures(1, &tex); free(t); free(o);
	return bad != 0;
}
int main(void) {
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cf; EGLint n = 0; eglChooseConfig(d, at, &cf, 1, &n);
	EGLint pa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 32, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, cf, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext x = eglCreateContext(d, cf, EGL_NO_CONTEXT, ca); eglMakeCurrent(d, s, s, x);
	GLuint p = glCreateProgram(), vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
	const char *a = "attribute vec2 q; varying vec2 uv; void main(){ uv = q * 0.5 + 0.5; gl_Position = vec4(q,0.,1.); }";
	const char *b = "precision mediump float; varying vec2 uv; uniform sampler2D t; void main(){ gl_FragColor = texture2D(t, uv); }";
	glShaderSource(vs, 1, &a, 0); glCompileShader(vs); glShaderSource(fs, 1, &b, 0); glCompileShader(fs);
	glAttachShader(p, vs); glAttachShader(p, fs); glBindAttribLocation(p, 0, "q"); glLinkProgram(p); glUseProgram(p);
	float v[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	glViewport(0, 0, 64, 32); glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, v); glEnableVertexAttribArray(0);
	static const int sz[][2] = { {64,64}, {256,2}, {256,1}, {512,2}, {128,2}, {2,256}, {1,256}, {256,4}, {256,8}, {100,2}, {300,2}, {64,1} };
	int bad = 0;
	for (unsigned i = 0; i < sizeof sz / sizeof sz[0]; i++) { bad += test(sz[i][0], sz[i][1], GL_NEAREST); bad += test(sz[i][0], sz[i][1], GL_LINEAR); }
	printf("thintex: %d failing cases\n", bad);
	return 0;
}
