/* glsuite: SGX535 GLES2 bring-up tests in one binary.
 *   glsuite [WxH] [test ...]      (no test = all; known-good first, multi-input last)
 * Tests: clear tri vary tex reload vu vmath depth blend | vary2 vartex tex2 const2 discard */
#include "gltest.h"
#include <math.h>

#define VS_POS "attribute vec4 pos; void main(){ gl_Position = pos; }\n"
static void quad(void)
{
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, gt_quad);
	glEnableVertexAttribArray(0);
	glDrawArrays(GL_TRIANGLES, 0, 6);
}
static void corners(const char *w, int r, int g, int b, int a, int tol)
{
	gt_expect(w, 0, 0, r, g, b, a, tol); gt_expect(w, W - 1, 0, r, g, b, a, tol);
	gt_expect(w, 0, H - 1, r, g, b, a, tol); gt_expect(w, W - 1, H - 1, r, g, b, a, tol);
	gt_expect(w, W / 2, H / 2, r, g, b, a, tol);
}

static void t_clear(void)
{
	glClearColor(0, 0, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT);
	corners("clear", 0, 0, 128, 255, 1);
}
static void t_tri(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	GLint p; glGetIntegerv(GL_CURRENT_PROGRAM, &p);
	glUniform4f(glGetUniformLocation(p, "c"), 0.0f, 1.0f, 0.0f, 1.0f);
	quad();
	corners("tri", 0, 255, 0, 255, 1);
}
static void t_vary(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_prog("attribute vec4 pos; varying vec4 v; void main(){ gl_Position = pos; v = vec4(pos.xy*0.5+0.5, 0.25, 1.0); }",
		"precision mediump float; varying vec4 v; void main(){ gl_FragColor = v; }");
	quad();
	gt_expect("vary bl", 0, 0, 2, 2, 64, 255, 4);
	gt_expect("vary br", W - 1, 0, 253, 2, 64, 255, 4);
	gt_expect("vary tl", 0, H - 1, 2, 253, 64, 255, 4);
	gt_expect("vary mid", W / 2, H / 2, 129, 129, 64, 255, 4);
}
static GLuint mktex(int w, int h, uint32_t (*f)(int, int))
{
	uint32_t *d = malloc(w * h * 4);
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) d[y * w + x] = f(x, y);
	GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	free(d); return t;
}
static uint32_t chk4(int x, int y) { return 0xff000000u | (x * 60) | ((y * 60) << 8) | (((x ^ y) & 1 ? 200 : 20) << 16); }
static uint32_t grn(int x, int y) { (void)x; (void)y; return 0xff00ff00u; }
static uint32_t blu(int x, int y) { (void)x; (void)y; return 0x80ff0000u; }
#define VS_TC "attribute vec4 pos; varying vec2 tc; void main(){ gl_Position = pos; tc = pos.xy*0.5+0.5; }"
static void check4x4(const char *w)
{
	for (int ty = 0; ty < 4; ty++) for (int tx = 0; tx < 4; tx++) {
		uint32_t e = chk4(tx, ty);
		gt_expect(w, tx * W / 4 + W / 8, ty * H / 4 + H / 8, e & 0xff, (e >> 8) & 0xff, (e >> 16) & 0xff, 255, 1);
	}
}
static void t_tex(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
	glActiveTexture(GL_TEXTURE0); mktex(4, 4, chk4); glUniform1i(glGetUniformLocation(p, "s"), 0);
	quad();
	check4x4("tex");
}
static void t_reload(void)
{
	glClearColor(0.5f, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_read();	/* end the render: the next one must reload */
	GLuint p = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(p, "c"), 0, 1, 0, 1);
	static const float half[] = { -1,-1, 0,-1, -1,1, 0,-1, 0,1, -1,1 };	/* left half */
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, half); glEnableVertexAttribArray(0);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	gt_expect("reload left", 1, H / 2, 0, 255, 0, 255, 1);
	gt_expect("reload right", W - 2, H / 2, 128, 0, 0, 255, 1);
}
static void t_vu(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog("attribute vec4 pos; uniform vec4 off; uniform vec4 col; varying vec4 v; void main(){ gl_Position = pos + off; v = col; }",
		"precision mediump float; varying vec4 v; void main(){ gl_FragColor = v; }");
	glUniform4f(glGetUniformLocation(p, "off"), 1, 0, 0, 0);	/* shift right by half */
	glUniform4f(glGetUniformLocation(p, "col"), 1, 1, 0, 1);
	quad();
	gt_expect("vu left", 1, H / 2, 0, 0, 0, 255, 1);
	gt_expect("vu right", W - 2, H / 2, 255, 255, 0, 255, 1);
}
static void t_vmath(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog("attribute vec4 pos; uniform mat4 m; uniform vec3 l; varying vec4 v; void main(){ gl_Position = m * vec4(pos.xy, 0.0, 1.0);"
		" float d = max(dot(normalize(l), vec3(0.0,0.0,1.0)), 0.0); v = vec4(d, 0.5*d, 0.0, 1.0); }",
		"precision mediump float; varying vec4 v; void main(){ gl_FragColor = v; }");
	float s = 0.5f, m[16] = { s,0,0,0, 0,s,0,0, 0,0,1,0, 0.5f,0.5f,0,1 };	/* scale 0.5, move to top right quarter */
	glUniformMatrix4fv(glGetUniformLocation(p, "m"), 1, GL_FALSE, m);
	glUniform3f(glGetUniformLocation(p, "l"), 0, 3, 4);	/* d = 0.8 */
	quad();
	gt_expect("vmath in", W * 3 / 4, H * 3 / 4, 204, 102, 0, 255, 3);
	gt_expect("vmath out", W / 4, H / 4, 0, 0, 0, 255, 1);
	gt_expect("vmath out2", W / 4, H * 3 / 4, 0, 0, 0, 255, 1);
}
static void t_depth(void)
{
	glClearColor(0, 0, 0, 1); glClearDepthf(1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS);
	GLuint p = gt_prog("attribute vec4 pos; uniform float z; void main(){ gl_Position = vec4(pos.xy, z, 1.0); }",
		"precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	GLint z = glGetUniformLocation(p, "z"), c = glGetUniformLocation(p, "c");
	glUniform1f(z, 0.0f); glUniform4f(c, 1, 0, 0, 1); quad();
	static const float half[] = { -1,-1, 0,-1, -1,1, 0,-1, 0,1, -1,1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, half);
	glUniform1f(z, 0.5f); glUniform4f(c, 0, 1, 0, 1); glDrawArrays(GL_TRIANGLES, 0, 6);	/* behind: hidden */
	glUniform1f(z, -0.5f); glUniform4f(c, 0, 0, 1, 1); glDrawArrays(GL_TRIANGLES, 0, 3);	/* in front: lower-left tri */
	glDisable(GL_DEPTH_TEST);
	gt_expect("depth front", 2, 2, 0, 0, 255, 255, 1);
	gt_expect("depth hidden", W / 4, H - 3, 255, 0, 0, 255, 1);
	gt_expect("depth plain", W - 3, H / 2, 255, 0, 0, 255, 1);
}
static void t_blend(void)
{
	glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(p, "c"), 1, 0, 0, 0.5f);
	glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	quad(); glDisable(GL_BLEND);
	corners("blend", 128, 0, 127, 191, 2);
}
/* ---- multi-input fragment programs ---- */
static void t_vary2(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_prog("attribute vec4 pos; varying vec4 v1; varying vec4 v2; void main(){ gl_Position = pos; v1 = vec4(0.8, 0.0, 0.2, 0.0); v2 = vec4(0.0, 0.6, 0.2, 1.0); }",
		"precision mediump float; varying vec4 v1; varying vec4 v2; void main(){ gl_FragColor = v1 + v2; }");
	quad();
	corners("vary2 (v1+v2)", 204, 153, 102, 255, 3);
}
static void t_vary2s(void)	/* the two varyings in separate channels: tells which one arrives where */
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_prog("attribute vec4 pos; varying vec4 v1; varying vec4 v2; void main(){ gl_Position = pos; v1 = vec4(0.8, 0.4, 0.2, 0.1); v2 = vec4(0.3, 0.6, 0.7, 0.9); }",
		"precision mediump float; varying vec4 v1; varying vec4 v2; void main(){ gl_FragColor = vec4(v1.x, v2.y, v1.z, v2.w); }");
	quad();
	corners("vary2s (v1.x v2.y v1.z v2.w)", 204, 153, 51, 230, 3);
}
static void t_vartex(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog("attribute vec4 pos; varying vec2 tc; varying vec4 v; void main(){ gl_Position = pos; tc = pos.xy*0.5+0.5; v = vec4(0.0, 0.0, 0.5, 1.0); }",
		"precision mediump float; varying vec2 tc; varying vec4 v; uniform sampler2D s; void main(){ gl_FragColor = vec4(texture2D(s, tc).rg, v.b, v.a); }");
	glActiveTexture(GL_TEXTURE0); mktex(4, 4, chk4); glUniform1i(glGetUniformLocation(p, "s"), 0);
	quad();
	for (int ty = 0; ty < 4; ty++) for (int tx = 0; tx < 4; tx++) {
		uint32_t e = chk4(tx, ty);
		gt_expect("vartex", tx * W / 4 + W / 8, ty * H / 4 + H / 8, e & 0xff, (e >> 8) & 0xff, 128, 255, 1);
	}
}
static void t_tex2(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s0; uniform sampler2D s1;"
		" void main(){ gl_FragColor = vec4(texture2D(s0, tc).r, texture2D(s1, tc).gb, 1.0); }");
	glActiveTexture(GL_TEXTURE0); mktex(4, 4, chk4);
	glActiveTexture(GL_TEXTURE1); mktex(4, 4, grn);
	glUniform1i(glGetUniformLocation(p, "s0"), 0); glUniform1i(glGetUniformLocation(p, "s1"), 1);
	quad();
	glActiveTexture(GL_TEXTURE0);
	for (int ty = 0; ty < 4; ty++) for (int tx = 0; tx < 4; tx++)
		gt_expect("tex2", tx * W / 4 + W / 8, ty * H / 4 + H / 8, chk4(tx, ty) & 0xff, 255, 0, 255, 1);
	(void)blu;
}
static void t_const2(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_prog("attribute vec4 pos; attribute vec4 a1; attribute vec4 a2; varying vec4 v; void main(){ gl_Position = pos; v = vec4(a1.x, a2.y, a1.z, a2.w); }",
		"precision mediump float; varying vec4 v; void main(){ gl_FragColor = v; }");
	glDisableVertexAttribArray(1); glDisableVertexAttribArray(2);
	glVertexAttrib4f(1, 0.8f, 0.4f, 0.2f, 0.1f);
	glVertexAttrib4f(2, 0.3f, 0.6f, 0.7f, 0.9f);
	quad();
	corners("const2 (a1.x a2.y a1.z a2.w)", 204, 153, 51, 230, 3);
}
static void t_discard(void)
{
	glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_prog(VS_TC, "precision mediump float; varying vec2 tc; void main(){ if (tc.x < 0.5) discard; gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }");
	quad();
	gt_expect("discard kept", W - 2, H / 2, 255, 0, 0, 255, 1);
	gt_expect("discard dropped", 1, H / 2, 0, 0, 255, 255, 1);
}

static void t_scissor(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST); glScissor(0, 0, W / 2, H);
	glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(p, "c"), 0, 1, 0, 1);
	glScissor(0, 0, W, H / 2); quad();
	glDisable(GL_SCISSOR_TEST);
	gt_expect("scissor clear+draw", 2, 2, 0, 255, 0, 255, 1);
	gt_expect("scissor clear only", 2, H - 3, 255, 0, 0, 255, 1);
	gt_expect("scissor draw only", W - 3, 2, 0, 255, 0, 255, 1);
	gt_expect("scissor none", W - 3, H - 3, 0, 0, 0, 255, 1);
}
static void t_stencil(void)
{
	glClearColor(0, 0, 0, 1); glClearStencil(0); glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	GLuint p = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	GLint c = glGetUniformLocation(p, "c");
	glEnable(GL_STENCIL_TEST);
	glStencilFunc(GL_ALWAYS, 1, 0xff); glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	glColorMask(0, 0, 0, 0);
	static const float half[] = { -1,-1, 0,-1, -1,1, 0,-1, 0,1, -1,1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, half); glEnableVertexAttribArray(0);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glColorMask(1, 1, 1, 1);
	glStencilFunc(GL_EQUAL, 1, 0xff); glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	glUniform4f(c, 0, 0, 1, 1); quad();
	glDisable(GL_STENCIL_TEST);
	gt_expect("stencil pass", 2, H / 2, 0, 0, 255, 255, 1);
	gt_expect("stencil fail", W - 3, H / 2, 0, 0, 0, 255, 1);
}
static void t_cull(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(p, "c"), 1, 1, 1, 1);
	glEnable(GL_CULL_FACE); glCullFace(GL_BACK);
	static const float ccw[] = { -1,-1, 0,-1, -1,1 }, cw[] = { 1,1, 1,-1, 0,1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, ccw); glEnableVertexAttribArray(0); glDrawArrays(GL_TRIANGLES, 0, 3);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, cw); glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisable(GL_CULL_FACE);
	gt_expect("cull front kept", 2, 2, 255, 255, 255, 255, 1);
	gt_expect("cull back culled", W - 3, H - 3, 0, 0, 0, 255, 1);
}
static void t_colormask(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(p, "c"), 1, 1, 1, 1);
	glColorMask(1, 0, 1, 0); quad(); glColorMask(1, 1, 1, 1);
	corners("colormask", 255, 0, 255, 255, 1);
}
static void t_points(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog("attribute vec4 pos; void main(){ gl_Position = pos; gl_PointSize = 8.0; }",
		"precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(p, "c"), 1, 1, 0, 1);
	static const float pt[] = { 0, 0 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pt); glEnableVertexAttribArray(0);
	glDrawArrays(GL_POINTS, 0, 1);
	gt_expect("point centre", W / 2, H / 2, 255, 255, 0, 255, 1);
	gt_expect("point edge", W / 2 + 3, H / 2 + 3, 255, 255, 0, 255, 1);
	gt_expect("point outside", W / 2 + 8, H / 2, 0, 0, 0, 255, 1);
}
static void t_lines(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(p, "c"), 0, 1, 1, 1);
	float y = (2.0f * (H / 2) + 1) / H - 1;	/* through the centre of row H/2 */
	float ln[] = { -1, y, 1, y };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, ln); glEnableVertexAttribArray(0);
	glDrawArrays(GL_LINES, 0, 2);
	gt_expect("line on", W / 2, H / 2, 0, 255, 255, 255, 1);
	gt_expect("line off", W / 2, H / 2 + 4, 0, 0, 0, 255, 1);
}
static uint32_t mip0(int x, int y) { (void)x; (void)y; return 0xff0000ffu; }
static void t_mip(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
	GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
	/* 64x64 red level 0, level 1+ green: a 64-wide target minifies 64x64 -> level 0 only at W=64; use a 256 texture */
	for (int l = 0, sz = 256; sz >= 1; l++, sz /= 2) {
		static const uint32_t lc[9] = { 0xff0000ffu, 0xff00ffffu, 0xff00ff00u, 0xffffff00u, 0xffff0000u,
						0xffff00ffu, 0xffffffffu, 0xff808080u, 0xff000080u };
		uint32_t *d = malloc(sz * sz * 4), v = lc[l];	/* level colours: red yellow GREEN cyan blue ... */
		for (int i = 0; i < sz * sz; i++) d[i] = v;
		glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, sz, sz, 0, GL_RGBA, GL_UNSIGNED_BYTE, d); free(d);
	}
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glUniform1i(glGetUniformLocation(p, "s"), 0);
	quad();
	(void)mip0;
	/* 256 -> W=64: level 2 (green) */
	{ uint32_t px = gt_px(W / 2, H / 2); printf("  mip: sampled colour %08x (level 0 ff0000ff, 1 ff00ffff, 2 ff00ff00, 3 ffffff00, 4 ffff0000)\n", px); }
	{	/* GL's level for NEAREST_MIPMAP_NEAREST: round(log2(rho)), rho = max(256/W, 256/H), 0 if <= 1 */
		static const uint32_t lc2[9] = { 0xff0000ffu, 0xff00ffffu, 0xff00ff00u, 0xffffff00u, 0xffff0000u,
						 0xffff00ffu, 0xffffffffu, 0xff808080u, 0xff000080u };
		double rho = fmax(256.0 / W, 256.0 / H); int lv = rho <= 1 ? 0 : (int)floor(log2(rho) + 0.5);
		if (lv > 8) lv = 8;
		uint32_t e = lc2[lv]; char nm[32]; snprintf(nm, sizeof nm, "mip level %d", lv);
		gt_expect(nm, W / 2, H / 2, e & 0xff, (e >> 8) & 0xff, (e >> 16) & 0xff, 255, 1);
	}
}
static void t_rgb565(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
	uint16_t d[4] = { 0xf800, 0x07e0, 0x001f, 0xffff };	/* red green / blue white */
	GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, d);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glUniform1i(glGetUniformLocation(p, "s"), 0);
	quad();
	gt_expect("565 red", W / 4, H / 4, 255, 0, 0, 255, 2);
	gt_expect("565 green", 3 * W / 4, H / 4, 0, 255, 0, 255, 2);
	gt_expect("565 blue", W / 4, 3 * H / 4, 0, 0, 255, 255, 2);
	gt_expect("565 white", 3 * W / 4, 3 * H / 4, 255, 255, 255, 255, 2);
}
static uint32_t npot(int x, int y) { return 0xff000000u | (x * 50) | ((y * 40) << 8); }
static void t_npot(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
	mktex(5, 3, npot); glUniform1i(glGetUniformLocation(p, "s"), 0);
	quad();
	for (int ty = 0; ty < 3; ty++) for (int tx = 0; tx < 5; tx++) {
		uint32_t e = npot(tx, ty);
		gt_expect("npot 5x3", (2 * tx + 1) * W / 10, (2 * ty + 1) * H / 6, e & 0xff, (e >> 8) & 0xff, 0, 255, 1);
	}
}
static void t_linear(void)
{
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
	GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
	uint32_t d[2] = { 0xff000000u, 0xffffffffu };
	GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, d);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glUniform1i(glGetUniformLocation(p, "s"), 0);
	quad();
	gt_expect("linear left", 1, H / 2, 0, 0, 0, 255, 3);
	gt_expect("linear mid", W / 2, H / 2, 128, 128, 128, 255, W < 64 ? 16 : 6);
	gt_expect("linear right", W - 2, H / 2, 255, 255, 255, 255, 3);
}

static void t_discardv(void)	/* discard with the varying as the colour: shows what tc holds */
{
	glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
	gt_prog(VS_TC, "precision mediump float; varying vec2 tc; void main(){ if (tc.x < 0.5) discard; gl_FragColor = vec4(tc, 0.0, 1.0); }");
	quad();
	gt_expect("discardv kept", W - 2, H / 2, (int)(255.0 * (W - 1.5) / W + 0.5), 128, 0, 255, 6);
	gt_expect("discardv dropped", 1, H / 2, 0, 0, 255, 255, 1);
}
static int tw_w, tw_h;
static uint32_t twpat(int x, int y) { return 0xff000000u | (x * 255 / (tw_w - 1 ? tw_w - 1 : 1)) | ((y * 255 / (tw_h - 1 ? tw_h - 1 : 1)) << 8); }
static void t_twid(void)	/* non-square POT textures (twiddled on the 535 now) */
{
	static const int sz[][2] = { { 8, 4 }, { 4, 8 }, { 16, 2 }, { 2, 2 }, { 2, 1 }, { 32, 8 } };
	for (unsigned k = 0; k < 6; k++) {
		tw_w = sz[k][0], tw_h = sz[k][1];
		glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
		GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
		mktex(tw_w, tw_h, twpat); glUniform1i(glGetUniformLocation(p, "s"), 0);
		quad();
		char nm[32]; snprintf(nm, sizeof nm, "twid %dx%d", tw_w, tw_h);
		for (int ty = 0; ty < tw_h; ty += tw_h > 1 ? tw_h - 1 : 1) for (int tx = 0; tx < tw_w; tx += tw_w - 1) {
			uint32_t e = twpat(tx, ty);
			gt_expect(nm, (2 * tx + 1) * W / (2 * tw_w), (2 * ty + 1) * H / (2 * tw_h), e & 0xff, (e >> 8) & 0xff, 0, 255, 2);
		}
	}
}
static void t_rtt(void)	/* sample a texture, render into it (535: relayout to linear), sample it again */
{
	GLuint p = gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
	GLuint t = mktex(4, 4, chk4); glUniform1i(glGetUniformLocation(p, "s"), 0);
	glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); quad();
	gt_expect("rtt before", W / 8, H / 8, chk4(0, 0) & 0xff, (chk4(0, 0) >> 8) & 0xff, (chk4(0, 0) >> 16) & 0xff, 255, 1);
	/* render into t: left half yellow over its old contents */
	GLuint f; glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { checks++; fails++; printf("  FAIL rtt fbo incomplete\n"); glBindFramebuffer(GL_FRAMEBUFFER, fbo); return; }
	glViewport(0, 0, 4, 4);
	GLuint q = gt_prog(VS_POS, "precision mediump float; uniform vec4 c; void main(){ gl_FragColor = c; }");
	glUniform4f(glGetUniformLocation(q, "c"), 1, 1, 0, 1);
	static const float half[] = { -1,-1, 0,-1, -1,1, 0,-1, 0,1, -1,1 };
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, half); glEnableVertexAttribArray(0);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, W, H);
	gt_prog(VS_TC, "precision mediump float; varying vec2 tc; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, tc); }");
	glBindTexture(GL_TEXTURE_2D, t);
	glClear(GL_COLOR_BUFFER_BIT); quad();
	gt_expect("rtt rendered half", W / 8, H / 8, 255, 255, 0, 255, 1);
	uint32_t e = chk4(3, 0);
	gt_expect("rtt kept half", 7 * W / 8, H / 8, e & 0xff, (e >> 8) & 0xff, (e >> 16) & 0xff, 255, 1);
}
static const struct { const char *n; void (*f)(void); } tests[] = {
	{ "clear", t_clear }, { "tri", t_tri }, { "vary", t_vary }, { "tex", t_tex }, { "reload", t_reload },
	{ "vu", t_vu }, { "vmath", t_vmath }, { "depth", t_depth }, { "blend", t_blend },
	{ "vary2", t_vary2 }, { "vary2s", t_vary2s }, { "vartex", t_vartex }, { "tex2", t_tex2 },
	{ "const2", t_const2 }, { "discard", t_discard }, { "discardv", t_discardv },
	{ "scissor", t_scissor }, { "stencil", t_stencil }, { "cull", t_cull }, { "colormask", t_colormask },
	{ "points", t_points }, { "lines", t_lines }, { "mip", t_mip }, { "rgb565", t_rgb565 },
	{ "npot", t_npot }, { "linear", t_linear }, { "twid", t_twid }, { "rtt", t_rtt },
};

int main(int argc, char **argv)
{
	int w = 64, h = 64, a = 1, nf = 0;
	if (argc > 1 && sscanf(argv[1], "%dx%d", &w, &h) == 2) a = 2;
	gt_init(w, h);
	const char *dump = getenv("GLDUMP");
	for (unsigned i = 0; i < sizeof tests / sizeof *tests; i++) {
		int want = a >= argc;
		for (int j = a; j < argc; j++) if (!strcmp(argv[j], tests[i].n)) want = 1;
		if (!want) continue;
		fails = checks = 0;
		tests[i].f();
		glUseProgram(0);
		nf += gt_done(tests[i].n);
		if (dump) { char p[256]; snprintf(p, sizeof p, "%s/%s.rgba", dump, tests[i].n); gt_dump(p); }
	}
	printf("glsuite: %d test(s) failed\n", nf);
	return nf != 0;
}
