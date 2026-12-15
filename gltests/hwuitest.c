/*
 * hwuitest: the GL features KitKat's HWUI leans on, each checked against expected pixels, through the
 * normal Android EGL path (libEGL -> libEGL_t4sgx -> Mesa sgx). Prints PASS/FAIL per case.
 * Cases: A8 sub-uploads (font cache), RGBA sub-uploads, re-upload after draw, FBO render-to-texture
 * (layers), scissor, stencil clip, premultiplied blend.
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 256
#define H 256
static GLuint prog_tex, prog_col, prog_a8;
static int fails;

static GLuint sh(GLenum t, const char *s)
{
	GLuint o = glCreateShader(t);
	glShaderSource(o, 1, &s, 0);
	glCompileShader(o);
	GLint ok = 0;
	glGetShaderiv(o, GL_COMPILE_STATUS, &ok);
	if (!ok) { char l[512]; glGetShaderInfoLog(o, 512, 0, l); printf("shader: %s\n", l); }
	return o;
}
static GLuint mkprog(const char *fs)
{
	const char *vs = "attribute vec2 p; attribute vec2 t; varying vec2 v; void main(){ v = t; gl_Position = vec4(p,0.,1.); }";
	GLuint p = glCreateProgram();
	glAttachShader(p, sh(GL_VERTEX_SHADER, vs));
	glAttachShader(p, sh(GL_FRAGMENT_SHADER, fs));
	glBindAttribLocation(p, 0, "p");
	glBindAttribLocation(p, 1, "t");
	glLinkProgram(p);
	return p;
}
/* quad covering pixels [x0,x1)x[y0,y1) of the W x H target, sampling tex coords s0..s1, t0..t1 */
static void quad(float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1)
{
	float X0 = x0 / W * 2 - 1, X1 = x1 / W * 2 - 1, Y0 = y0 / H * 2 - 1, Y1 = y1 / H * 2 - 1;
	float v[] = { X0, Y0, s0, t0, X1, Y0, s1, t0, X0, Y1, s0, t1, X1, Y1, s1, t1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, 0, 16, v);
	glVertexAttribPointer(1, 2, GL_FLOAT, 0, 16, v + 2);
	glEnableVertexAttribArray(0);
	glEnableVertexAttribArray(1);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static void px(int x, int y, unsigned char o[4]) { glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, o); }
static int near(int a, int b) { return abs(a - b) <= 3; }
static void check(const char *name, int x, int y, int r, int g, int b, int a)
{
	unsigned char o[4];
	px(x, y, o);
	int ok = near(o[0], r) && near(o[1], g) && near(o[2], b) && (a < 0 || near(o[3], a));
	if (!ok) fails++;
	printf("%s %-34s at(%3d,%3d) got %02x%02x%02x%02x want %02x%02x%02x%02x\n", ok ? "PASS" : "FAIL", name, x, y,
	       o[0], o[1], o[2], o[3], r, g, b, a < 0 ? 0 : a);
}
static void clear(float r, float g, float b, float a)
{
	glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND);
	glClearColor(r, g, b, a);
	glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

int main(void)
{
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	eglInitialize(d, 0, 0);
	EGLint at[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8,
			EGL_ALPHA_SIZE, 8, EGL_STENCIL_SIZE, 8, EGL_NONE };
	EGLConfig c; EGLint n = 0;
	if (!eglChooseConfig(d, at, &c, 1, &n) || !n) { printf("no config\n"); return 1; }
	EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(d, c, pa);
	EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, ca);
	eglMakeCurrent(d, s, s, x);
	glViewport(0, 0, W, H);
	prog_tex = mkprog("precision mediump float; varying vec2 v; uniform sampler2D t; void main(){ gl_FragColor = texture2D(t, v); }");
	prog_a8 = mkprog("precision mediump float; varying vec2 v; uniform sampler2D t; uniform vec4 c; void main(){ gl_FragColor = c * texture2D(t, v).a; }");
	prog_col = mkprog("precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

	/* 1. A8 font cache: 1024x512 GL_ALPHA, empty, then odd sub-uploads; draw the 256x256 corner 1:1 */
	{
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 1024, 512, 0, GL_ALPHA, GL_UNSIGNED_BYTE, NULL);
		unsigned char g1[13 * 7], g2[30 * 20];
		memset(g1, 0xc0, sizeof g1);
		for (int i = 0; i < 30 * 20; i++) g2[i] = (unsigned char)(i % 30 * 8);	/* ramp along x */
		glTexSubImage2D(GL_TEXTURE_2D, 0, 5, 3, 13, 7, GL_ALPHA, GL_UNSIGNED_BYTE, g1);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 100, 50, 30, 20, GL_ALPHA, GL_UNSIGNED_BYTE, g2);
		clear(0, 0, 0, 0);
		glUseProgram(prog_a8);
		glUniform4f(glGetUniformLocation(prog_a8, "c"), 1, 1, 1, 1);
		quad(0, 0, 256, 256, 0, 0, 256 / 1024.f, 256 / 512.f);
		check("A8 subupload 13x7 @5,3", 10, 6, 0xc0, 0xc0, 0xc0, 0xc0);
		check("A8 outside glyph (zero)", 30, 30, 0, 0, 0, 0);
		check("A8 subupload 30x20 @100,50 x0", 100, 55, 0, 0, 0, 0);
		check("A8 subupload 30x20 @100,50 x10", 110, 55, 80, 80, 80, 80);
		check("A8 subupload 30x20 @100,50 x29", 129, 60, 232, 232, 232, 232);
		/* 2. re-upload into the same texture after it was drawn (HWUI adds glyphs every frame) */
		unsigned char g3[8 * 8]; memset(g3, 0x40, sizeof g3);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 200, 200, 8, 8, GL_ALPHA, GL_UNSIGNED_BYTE, g3);
		clear(0, 0, 0, 0);
		quad(0, 0, 256, 256, 0, 0, 256 / 1024.f, 256 / 512.f);
		check("A8 second upload after draw", 203, 203, 0x40, 0x40, 0x40, 0x40);
		check("A8 first upload still there", 10, 6, 0xc0, 0xc0, 0xc0, 0xc0);
	}
	/* 1b. A8 variants: full upload sizes, and L8 / LA88 for comparison */
	{
		struct { const char *n; GLenum f; int w, h, bpp; } cs[] = {
			{ "A8 full 64x64", GL_ALPHA, 64, 64, 1 }, { "A8 full 100x40 NPOT", GL_ALPHA, 100, 40, 1 },
			{ "A8 full 1024x512", GL_ALPHA, 1024, 512, 1 }, { "L8 full 64x64", GL_LUMINANCE, 64, 64, 1 },
			{ "LA88 full 64x64", GL_LUMINANCE_ALPHA, 64, 64, 2 } };
		for (unsigned k = 0; k < sizeof cs / sizeof cs[0]; k++) {
			GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
			unsigned char *b = malloc(cs[k].w * cs[k].h * cs[k].bpp);
			memset(b, 0x90, cs[k].w * cs[k].h * cs[k].bpp);
			glTexImage2D(GL_TEXTURE_2D, 0, cs[k].f, cs[k].w, cs[k].h, 0, cs[k].f, GL_UNSIGNED_BYTE, b);
			free(b);
			clear(0, 0, 0, 0);
			glUseProgram(prog_tex);
			quad(0, 0, 64, 64, 0, 0, 1, 1);
			int a = cs[k].f == GL_LUMINANCE ? 0xff : 0x90, c = cs[k].f == GL_ALPHA ? 0 : 0x90;
			check(cs[k].n, 30, 30, c, c, c, a);
		}
	}
	/* 3. RGBA NPOT texture + sub-upload */
	{
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		unsigned char *b = calloc(200 * 150, 4);
		for (int i = 0; i < 200 * 150; i++) { b[i * 4] = 0x20; b[i * 4 + 3] = 0xff; }
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 200, 150, 0, GL_RGBA, GL_UNSIGNED_BYTE, b);
		unsigned char p[17 * 9 * 4];
		for (int i = 0; i < 17 * 9; i++) { p[i * 4] = 0; p[i * 4 + 1] = 0xe0; p[i * 4 + 2] = 0; p[i * 4 + 3] = 0xff; }
		glTexSubImage2D(GL_TEXTURE_2D, 0, 31, 41, 17, 9, GL_RGBA, GL_UNSIGNED_BYTE, p);
		clear(0, 0, 0, 0);
		glUseProgram(prog_tex);
		quad(0, 0, 200, 150, 0, 0, 1, 1);
		check("RGBA NPOT base", 5, 5, 0x20, 0, 0, 0xff);
		check("RGBA NPOT subupload 17x9 @31,41", 35, 45, 0, 0xe0, 0, 0xff);
		free(b);
	}
	/* 3b. RGBA POT (twiddled) texture + sub-uploads past the first tile */
	{
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		unsigned char p1[30 * 20 * 4], p2[8 * 8 * 4];
		for (int i = 0; i < 30 * 20; i++) { p1[i*4] = 0xe0; p1[i*4+1] = 0; p1[i*4+2] = 0; p1[i*4+3] = 0xff; }
		for (int i = 0; i < 8 * 8; i++) { p2[i*4] = 0; p2[i*4+1] = 0; p2[i*4+2] = 0xe0; p2[i*4+3] = 0xff; }
		glTexSubImage2D(GL_TEXTURE_2D, 0, 100, 50, 30, 20, GL_RGBA, GL_UNSIGNED_BYTE, p1);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 5, 3, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, p2);
		clear(0, 0, 0, 0);
		glUseProgram(prog_tex);
		quad(0, 0, 256, 256, 0, 0, 1, 1);
		check("RGBA POT subupload @5,3 (tile 0)", 8, 6, 0, 0, 0xe0, 0xff);
		check("RGBA POT subupload @100,50", 110, 55, 0xe0, 0, 0, 0xff);
		check("RGBA POT subupload @100,50 far", 129, 60, 0xe0, 0, 0, 0xff);
	}
	/* 3c. layout probe: POT 64x64 full upload, texel = (x*4, y*4, 0x55, ff); sample spots */
	{
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		unsigned char b[64 * 64 * 4];
		for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
			unsigned char *q = b + (y * 64 + x) * 4; q[0] = x * 4; q[1] = y * 4; q[2] = 0x55; q[3] = 0xff; }
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, b);
		clear(0, 0, 0, 0);
		glUseProgram(prog_tex);
		quad(0, 0, 64, 64, 0, 0, 1, 1);
		int sp[][2] = { { 3, 2 }, { 20, 2 }, { 2, 20 }, { 40, 10 }, { 10, 40 }, { 50, 50 }, { 63, 63 } };
		for (int i = 0; i < 7; i++) check("POT layout probe", sp[i][0], sp[i][1], sp[i][0] * 4, sp[i][1] * 4, 0x55, 0xff);
	}
	/* 4. FBO render-to-texture (HWUI layers), then sample it */
	{
		GLuint t, f; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 160, 120, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
		printf("     FBO status 0x%x\n", glCheckFramebufferStatus(GL_FRAMEBUFFER));
		glViewport(0, 0, 160, 120);
		glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
		glUseProgram(prog_col);
		glUniform4f(glGetUniformLocation(prog_col, "c"), 1, 1, 0, 1);
		{	/* yellow in the left half of the layer */
			float v[] = { -1, -1, 0, 0, 0, -1, 0, 0, -1, 1, 0, 0, 0, 1, 0, 0 };
			glVertexAttribPointer(0, 2, GL_FLOAT, 0, 16, v); glEnableVertexAttribArray(0);
			glDisableVertexAttribArray(1); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		}
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glViewport(0, 0, W, H);
		clear(0, 0, 0, 0);
		glUseProgram(prog_tex); glBindTexture(GL_TEXTURE_2D, t);
		quad(0, 0, 160, 120, 0, 0, 1, 1);
		check("FBO layer left (yellow)", 20, 60, 0xff, 0xff, 0, 0xff);
		check("FBO layer right (blue)", 140, 60, 0, 0, 0xff, 0xff);
		check("FBO layer bottom-left orient", 5, 5, 0xff, 0xff, 0, 0xff);
	}
	/* 5. scissor */
	{
		clear(0, 0, 0, 1);
		glEnable(GL_SCISSOR_TEST); glScissor(40, 30, 50, 20);
		glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
		glUseProgram(prog_col); glUniform4f(glGetUniformLocation(prog_col, "c"), 0, 1, 0, 1);
		glScissor(150, 150, 30, 30);
		quad(0, 0, 256, 256, 0, 0, 1, 1);
		glDisable(GL_SCISSOR_TEST);
		check("scissor clear inside", 60, 40, 0xff, 0, 0, 0xff);
		check("scissor clear outside", 20, 20, 0, 0, 0, 0xff);
		check("scissor draw inside", 160, 160, 0, 0xff, 0, 0xff);
		check("scissor draw outside", 200, 200, 0, 0, 0, 0xff);
	}
	/* 6. stencil clip (HWUI non-rect clips) */
	{
		clear(0, 0, 0, 1);
		glEnable(GL_STENCIL_TEST);
		glStencilFunc(GL_ALWAYS, 1, 0xff); glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
		glColorMask(0, 0, 0, 0);
		glUseProgram(prog_col);
		quad(0, 0, 100, 256, 0, 0, 1, 1);	/* stencil = 1 on the left 100 px */
		glColorMask(1, 1, 1, 1);
		glStencilFunc(GL_EQUAL, 1, 0xff); glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
		glUniform4f(glGetUniformLocation(prog_col, "c"), 0, 0, 1, 1);
		quad(0, 0, 256, 256, 0, 0, 1, 1);
		glDisable(GL_STENCIL_TEST);
		check("stencil pass (left)", 50, 128, 0, 0, 0xff, 0xff);
		check("stencil fail (right)", 200, 128, 0, 0, 0, 0xff);
	}
	/* 7. premultiplied blending */
	{
		clear(0, 0, 1, 1);	/* blue */
		glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		glUseProgram(prog_col); glUniform4f(glGetUniformLocation(prog_col, "c"), 0.5f, 0, 0, 0.5f);
		quad(0, 0, 256, 256, 0, 0, 1, 1);
		glDisable(GL_BLEND);
		check("premultiplied blend", 128, 128, 0x80, 0, 0x80, -1);
	}
	printf("glerror 0x%x, %d failures\n", glGetError(), fails);
	return 0;
}
