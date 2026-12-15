/* gltest.h: tiny EGL (surfaceless) + GLES2 harness for the SGX535 bring-up tests.
 * Renders into an FBO (RGBA texture), reads back with glReadPixels, compares. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static int W = 64, H = 64, fails = 0, checks = 0, rbswap = 0;
static GLuint fbo, fbtex;

static void die(const char *m) { fprintf(stderr, "FATAL: %s (gl 0x%x egl 0x%x)\n", m, glGetError(), eglGetError()); exit(2); }

static void gt_init(int w, int h)
{
	W = w; H = h;
	PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	EGLDisplay d = gpd ? gpd(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
	if (d == EGL_NO_DISPLAY) d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (!eglInitialize(d, NULL, NULL)) die("eglInitialize");
	eglBindAPI(EGL_OPENGL_ES_API);
	EGLint ca[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_DEPTH_SIZE, 16, EGL_NONE };
	EGLConfig c; EGLint n = 0;
	if (!eglChooseConfig(d, ca, &c, 1, &n) || !n) {
		EGLint cb[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
		if (!eglChooseConfig(d, cb, &c, 1, &n) || !n) c = (EGLConfig)0; /* EGL_NO_CONFIG_KHR */
	}
	EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, xa);
	if (!x) die("eglCreateContext");
	if (!eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, x)) die("eglMakeCurrent");
	glGenTextures(1, &fbtex); glBindTexture(GL_TEXTURE_2D, fbtex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbtex, 0);
	if (!getenv("GLNODEPTH")) {	/* a depth renderbuffer (GLNODEPTH=1: none) */
		/* packed depth+stencil (OES_packed_depth_stencil), else depth only */
		GLuint rb; glGenRenderbuffers(1, &rb); glBindRenderbuffer(GL_RENDERBUFFER, rb);
		glRenderbufferStorage(GL_RENDERBUFFER, 0x88F0 /* DEPTH24_STENCIL8_OES */, W, H);
		if (glGetError() == GL_NO_ERROR) {
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb);
		} else {
			glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, W, H);
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
			printf("note: no packed depth-stencil, depth only\n");
		}
	}
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("fbo incomplete");
	glViewport(0, 0, W, H);
	glBindTexture(GL_TEXTURE_2D, 0);
	static int once;
	if (!once++) printf("renderer: %s\n", glGetString(GL_RENDERER));
	/* R/B order of the readback: an RGBA texture target read back as BGRA is a driver bug, reported
	 * once and compensated so the other checks still mean something (GLNOSWAP=1: don't compensate) */
	{
		uint32_t p = 0;
		glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glFinish();
		glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &p);
		if ((p & 0xff) < 0x80 && ((p >> 16) & 0xff) > 0x80) {
			printf("DRIVER BUG: RGBA texture render target reads back R/B SWAPPED (clear red -> %08x)%s\n",
			       p, getenv("GLNOSWAP") ? "" : "; compensating");
			rbswap = !getenv("GLNOSWAP");
		}
	}
}

static GLuint gt_shader(GLenum t, const char *s)
{
	GLuint o = glCreateShader(t); GLint ok;
	glShaderSource(o, 1, &s, NULL); glCompileShader(o);
	glGetShaderiv(o, GL_COMPILE_STATUS, &ok);
	if (!ok) { char l[2048]; glGetShaderInfoLog(o, sizeof l, NULL, l); fprintf(stderr, "%s\n", l); die("compile"); }
	return o;
}

/* attributes bound: 0 pos, 1 a1, 2 a2 */
static GLuint gt_prog(const char *vs, const char *fs)
{
	GLuint p = glCreateProgram(); GLint ok;
	glAttachShader(p, gt_shader(GL_VERTEX_SHADER, vs));
	glAttachShader(p, gt_shader(GL_FRAGMENT_SHADER, fs));
	glBindAttribLocation(p, 0, "pos"); glBindAttribLocation(p, 1, "a1"); glBindAttribLocation(p, 2, "a2");
	glLinkProgram(p); glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) { char l[2048]; glGetProgramInfoLog(p, sizeof l, NULL, l); fprintf(stderr, "%s\n", l); die("link"); }
	glUseProgram(p);
	return p;
}

static uint32_t *gt_read(void)
{
	static uint32_t *px;
	px = realloc(px, (size_t)W * H * 4);
	glFinish();
	glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
	return px;
}

/* pixel at (x, y), y from the bottom (GL), packed as 0xAABBGGRR (bytes R,G,B,A) */
static uint32_t gt_px(int x, int y) { return gt_read()[y * W + x]; }

static int near8(int a, int b, int tol) { return abs(a - b) <= tol; }

static int gt_expect(const char *what, int x, int y, int r, int g, int b, int a, int tol)
{
	uint32_t p = gt_read()[y * W + x];
	int pr = p & 0xff, pg = (p >> 8) & 0xff, pb = (p >> 16) & 0xff, pa = p >> 24;
	if (rbswap) { int t = pr; pr = pb; pb = t; }
	int ok = near8(pr, r, tol) && near8(pg, g, tol) && near8(pb, b, tol) && near8(pa, a, tol);
	checks++;
	if (!ok) { fails++; printf("  FAIL %s @(%d,%d): got %02x %02x %02x %02x want %02x %02x %02x %02x\n",
		what, x, y, pr, pg, pb, pa, r, g, b, a); }
	return ok;
}

/* fullscreen quad as two triangles, attribute 0 vec2 */
static const float gt_quad[] = { -1,-1, 1,-1, -1,1, 1,-1, 1,1, -1,1 };

static int gt_done(const char *name)
{
	printf("%s: %s (%d/%d checks)\n", name, fails ? "FAIL" : "PASS", checks - fails, checks);
	return fails ? 1 : 0;
}

static void gt_dump(const char *path)
{
	FILE *f = fopen(path, "wb"); if (!f) return;
	fwrite(gt_read(), 4, (size_t)W * H, f); fclose(f);
}
