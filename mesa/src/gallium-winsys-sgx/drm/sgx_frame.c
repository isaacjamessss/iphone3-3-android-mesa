/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * sgxws: SGX545 frames from GL-level parameters.  See sgx_frame.h.
 *
 * Tags in the comments follow docs/STATE.md: [C] hardware (a replay or
 * this driver on the board), [D] capture (the command streams of another
 * driver's frames), [G] guess (a value that works, its meaning unknown).
 */

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <xf86drm.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/u_debug.h"
#include "util/half_float.h"
#include "util/u_math.h"

#include "sgx_csb.h"
#include "sgx_frame.h"
#include "sgx_opt.h"
#include "sgx_pds.h"

/* Placement: PDS programs on 64 bytes, USSE programs on 128, DMA sources on
 * 32 [D: captured PDS programs start on 32; G: what the hardware needs is
 * untested] */
#define PDS_ALIGN  0x40
#define USSE_ALIGN 0x80
#define DMA_ALIGN  0x20

#define H_GENERAL   SGX_HEAP_GENERAL
#define H_PIXSHADER SGX_HEAP_PIXSHADER
#define H_VTXSHADER SGX_HEAP_VTXSHADER
#define H_PDSPIXEL  SGX_HEAP_PDSPIXEL
#define H_PDSVERTEX SGX_HEAP_PDSVERTEX

#define f32    sgxws_f32

uint32_t
sgxws_f32(float x)
{
   uint32_t u;

   memcpy(&u, &x, 4);
   return u;
}

/* float -> IEEE half, round to nearest even (finite inputs) */
uint32_t
sgxws_f16(float x)
{
   uint32_t u = f32(x), s = (u >> 16) & 0x8000, m = u & 0x7fffff;
   int e = (int)((u >> 23) & 0xff) - 127 + 15;

   if (e >= 31)
      return s | 0x7c00;
   if (e <= 0) {
      if (e < -10)
         return s;
      m |= 0x800000;
      uint32_t sh = (uint32_t)(14 - e), r = m >> sh, rem = m & ((1u << sh) - 1),
               half = 1u << (sh - 1);

      if (rem > half || (rem == half && (r & 1)))
         r++;
      return s | r;
   }
   uint32_t r = (uint32_t)e << 10 | m >> 13, rem = m & 0x1fff;

   if (rem > 0x1000 || (rem == 0x1000 && (r & 1)))
      r++;
   return s | r;
}

static uint32_t
u8(float x)
{
   return x <= 0 ? 0 : x >= 1 ? 255 : (uint32_t)lrintf(x * 255.0f);
}

/* ------------------------------------------------------------------ memory */

int
sgxws_bo_alloc_heap(struct sgxws_dev *d, struct sgxws_bo *bo,
                    enum sgx_heap heap, uint32_t attribs, uint32_t size,
                    uint32_t align)
{
   return d->kif->bo_alloc(d, bo, heap, attribs, size, align);
}

void
sgxws_bo_prepare_target(struct sgxws_dev *d, struct sgxws_bo *bo)
{
   if (d->kif->bo_prepare_target)
      d->kif->bo_prepare_target(d, bo);
}

bool
sgxws_target_twiddled(const struct sgxws_target *t)
{
   return t->t1_layout == SGX_TEXSTATE_LAYOUT_TWIDDLED;
}

void
sgxws_bo_cpu_written(struct sgxws_bo *bo)
{
   if (bo->impl)
      bo->impl->cpu_dirty = true;
}

/* once a process: what the texture heap couldn't hold goes to the general
 * heap */
static void
texture_heap_full(void)
{
   static bool said;

   if (!said) {
      said = true;
      mesa_logw("sgx: the texture heap is full; sampled buffers go to the "
                "general heap");
   }
}

int
sgxws_bo_alloc(struct sgxws_dev *d, struct sgxws_bo *bo, enum sgxws_mem mem,
               uint32_t size, uint32_t align)
{
   int e;

   /* Whatever the texture unit samples lives in the texture heap: render
    * targets are sampled too (FBO textures, the back buffer a blit reads).
    * Sampling from elsewhere hangs some cores (the sample cache erratum,
    * sgx_core.sample_texture_heap_only); the general heap only when the
    * texture heap is full. */
   switch (mem) {
   case SGXWS_MEM_RENDER_TARGET:
      e = d->core->sample_texture_heap_only
             ? sgxws_bo_alloc_heap(d, bo, SGX_HEAP_TEXTURE, SGXWS_ATTRIBS_COLOR,
                                   size, align)
             : -ENOMEM;
      if (e) {
         texture_heap_full();
         e = sgxws_bo_alloc_heap(d, bo, SGX_HEAP_GENERAL, SGXWS_ATTRIBS_COLOR,
                                 size, align);
      }
      if (!e)
         sgxws_bo_prepare_target(d, bo);
      return e;
   case SGXWS_MEM_TEXTURE:
      e = sgxws_bo_alloc_heap(d, bo, SGX_HEAP_TEXTURE, 0x3, size, align);
      if (e) {
         texture_heap_full();
         e = sgxws_bo_alloc_heap(d, bo, SGX_HEAP_GENERAL, 0x3, size, align);
      }
      return e;
   case SGXWS_MEM_VERTEX:
      return sgxws_bo_alloc_heap(d, bo, SGX_HEAP_GENERAL, 0x1, size, align);
   case SGXWS_MEM_ZLS: /* the 3D writes it: read and write */
      return sgxws_bo_alloc_heap(d, bo, SGX_HEAP_GENERAL, 0x3, size, align);
   }
   return -EINVAL;
}

int
sgxws_bo_wrap(struct sgxws_dev *d, struct sgxws_bo *bo, void *cpu,
              uint32_t size)
{
   return d->kif->bo_wrap ? d->kif->bo_wrap(d, bo, cpu, size) : -ENOTSUP;
}

bool
sgxws_dev_has_dmabuf(const struct sgxws_dev *d)
{
   return d->kif->bo_import != NULL;
}

int
sgxws_bo_import(struct sgxws_dev *d, struct sgxws_bo *bo, int dmabuf_fd,
                uint32_t size)
{
   return d->kif->bo_import ? d->kif->bo_import(d, bo, dmabuf_fd, size)
                            : -ENOTSUP;
}

int
sgxws_bo_export(struct sgxws_dev *d, const struct sgxws_bo *bo, int *dmabuf_fd)
{
   return d->kif->bo_export ? d->kif->bo_export(d, bo, dmabuf_fd) : -ENOTSUP;
}

void
sgxws_bo_set_cpu_dirty(struct sgxws_bo *bo)
{
   if (bo->impl)
      bo->impl->cpu_dirty = true;
}

int
sgxws_bo_kms_handle(const struct sgxws_bo *bo, uint32_t *handle)
{
   return bo->impl && bo->impl->kif->bo_kms_handle
             ? bo->impl->kif->bo_kms_handle(bo, handle)
             : -ENOTSUP;
}

void
sgxws_bo_free(struct sgxws_dev *d, struct sgxws_bo *bo)
{
   if (!bo->impl)
      return;
   d->kif->bo_free(d, bo);
   bo->impl = NULL;
   bo->va = 0;
   bo->map = NULL;
}

int
sgxws_bo_wait(const struct sgxws_bo *bo, unsigned timeout_ms)
{
   return bo->impl ? bo->impl->kif->bo_wait(bo, timeout_ms) : 0;
}

static int
ring_init(struct sgxws_dev *d, struct sgxws_ring *r, enum sgx_heap heap,
          uint32_t size)
{
   int e = sgxws_bo_alloc_heap(d, &r->bo, heap, 0x1, size, 0x1000);

   r->size = size;
   r->ds535 = d->core && d->core->forms == SGX_FORMS_535;
   /* nothing at a heap's first byte: a PDS state word or DOUTU word of 0 would
    * name it */
   r->used = r->mark = 0x100;
   return e;
}

static void
ring_mark(struct sgxws_ring *r)
{
   r->mark = r->used;
   r->part = ((r->size - r->mark) / r->parts) & ~0xffu;
   r->hi = r->mark + r->part;
}

/* record into slot k: what the frame there before wrote is done with */
static void memo_reset(struct sgxws_pds_memo *m);

static void
ring_use_slot(struct sgxws_ring *r, unsigned k)
{
   if (r->memo)
      memo_reset(r->memo);
   r->used = r->mark + k * r->part;
   r->hi = r->used + r->part;
}

static uint32_t
ring_room(const struct sgxws_ring *r)
{
   return (r->hi ? r->hi : r->size) - r->used;
}

/* where something landed: device address and CPU pointer */
struct sgxws_ptr {
   uint32_t va;
   uint32_t *p;
};

static struct sgxws_ptr
ring_alloc(struct sgxws_ring *r, uint32_t size, uint32_t align)
{
   struct sgxws_ptr p;
   uint32_t o = (r->used + align - 1) & ~(align - 1);

   if (o + size > (r->hi ? r->hi : r->size)) {
      /* sgxws_draw keeps the frame rings from filling; this is a bug */
      mesa_loge("sgx: ring at %#x full (%#x + %#x)", r->bo.va, o, size);
      abort();
   }
   r->used = o + size;
   p.va = r->bo.va + o;
   p.p = r->bo.map + o / 4;
   return p;
}

/* ------------------------------------------------------------------ USSE */

/* A USSE heap is cut into 512 KiB code base windows: a task runs from the
 * window its DOUTU names, and its absolute targets (phas.i, ba) count from
 * that window's start, not the heap's (ISA.md) */
#define USSE_WINDOW_SHIFT 19
#define USSE_WINDOW_MASK ((1u << USSE_WINDOW_SHIFT) - 1)

static uint32_t
usse_heap_off(const struct sgxws_ctx *c, uint32_t va, bool vertex)
{
   return va - c->dev->heap_base[vertex ? H_VTXSHADER : H_PIXSHADER];
}

static bool
code_chunk_init(struct sgxws_dev *d, struct sgxws_code_chunk *k,
                enum sgx_heap heap, uint32_t size)
{
   /* aligned to its size: a chunk never straddles a 512K code base window */
   uint32_t al = 1u << util_logbase2_ceil(size);

   if (sgxws_bo_alloc_heap(d, &k->r.bo, heap, 0x1, size, al))
      return false;
   if ((k->r.bo.va - d->heap_base[heap]) >> USSE_WINDOW_SHIFT) {
      static bool once;

      if (!once)
         mesa_logi("sgx: program code past the first 512 KiB window (%s heap)",
                   heap == H_VTXSHADER ? "vertex" : "pixel");
      once = true;
   }
   k->r.size = size;
   /* nothing at a heap's first byte: a DOUTU word of 0 would name it */
   k->r.used = 0x100;
   return true;
}

/* empty a chunk no render runs code from any more */
static void
code_chunk_reset(struct sgxws_ctx *c, struct sgxws_code_chunk *k)
{
   if (c->dev->kif->code_reset && c->dev->kif->code_reset(c->dev, &k->r.bo))
      mesa_loge("sgx: code chunk reset failed");
   memset(k->r.bo.map, 0, k->r.size);
   k->r.used = 0x100;
   k->r.uploaded = 0;
}

/* room for size bytes of code: the current chunk, an emptied one, a new one,
 * or one waited for; NULL when the heap is full of live programs */
static struct sgxws_code_chunk *
code_room(struct sgxws_ctx *c, struct sgxws_code *code, uint32_t size)
{
   uint32_t need = size + USSE_ALIGN;
   struct sgxws_code_chunk *k, **grown;

   if (code->n) {
      k = code->chunk[code->cur];
      if (k->r.size - k->r.used >= need)
         return k;
   }
   sgxws_done_seq(c);
   for (int pass = 0; pass < 2; pass++) {
      for (unsigned i = 0; i < code->n; i++) {
         k = code->chunk[i];
         if (k->live || k->r.size - 0x100 < need)
            continue;
         if (sgxws_seq_after(k->free_seq, c->done_seq)) {
            /* the second pass waits, the heap being full, for a kick that
             * was made (not the frame being recorded) */
            if (!pass || k->free_seq == sgxws_next_seq(c) ||
                sgxws_wait_seq(c, k->free_seq, 2000))
               continue;
         }
         code_chunk_reset(c, k);
         code->cur = i;
         return k;
      }
      if (pass)
         break;
      k = calloc(1, sizeof(*k));
      grown = realloc(code->chunk, (code->n + 1) * sizeof(*grown));
      if (k && grown) {
         code->chunk = grown;
         if (code_chunk_init(c->dev, k, code->heap,
                             MAX2(SGXWS_CODE_CHUNK, align(need, 0x1000)))) {
            code->chunk[code->n] = k;
            code->cur = code->n++;
            return k;
         }
      } else if (grown) {
         code->chunk = grown;
      }
      free(k);
   }
   return NULL;
}

/* a program's code, 0 when there is no room for it */
uint32_t
sgxws_usse_upload(struct sgxws_ctx *c, bool vertex, const uint32_t *w,
                  unsigned n, const uint8_t *reloc, unsigned nreloc)
{
   struct sgxws_code_chunk *k = code_room(c, &c->usse[vertex], n * 8);
   struct sgxws_ptr p;
   uint32_t pc0;

   if (!k) {
      mesa_loge("sgx: %s program code is full", vertex ? "vertex" : "pixel");
      return 0;
   }
   k->live++;
   p = ring_alloc(&k->r, n * 8, USSE_ALIGN);
   /* from the start of the program's code base window (doutu_w0) */
   pc0 = (usse_heap_off(c, p.va, vertex) & USSE_WINDOW_MASK) / 8;
   memcpy(p.p, w, n * 8);
   /* phas.i targets are absolute, in instructions (ISA.md) */
   for (unsigned i = 0; i < nreloc; i++)
      p.p[2 * reloc[i]] += pc0;
   return p.va;
}

void
sgxws_code_free(struct sgxws_ctx *c, uint32_t va)
{
   if (!va)
      return;
   for (unsigned v = 0; v < 2; v++) {
      struct sgxws_code *code = &c->usse[v];

      for (unsigned i = 0; i < code->n; i++) {
         struct sgxws_code_chunk *k = code->chunk[i];

         if (va >= k->r.bo.va && va < k->r.bo.va + k->r.size) {
            assert(k->live);
            k->live--;
            /* the frame being recorded may still draw with it */
            k->free_seq = sgxws_next_seq(c);
            return;
         }
      }
   }
   mesa_loge("sgx: freeing code at %#x that isn't a program", va);
}

static void
code_fini(struct sgxws_ctx *c, struct sgxws_code *code)
{
   for (unsigned i = 0; i < code->n; i++) {
      sgxws_bo_free(c->dev, &code->chunk[i]->r.bo);
      free(code->chunk[i]);
   }
   free(code->chunk);
}

static uint32_t
usse_load(struct sgxws_ctx *c, const struct sgx_fixed_prog *pr, bool vertex)
{
   return sgxws_usse_upload(c, vertex, pr->w, pr->n, pr->reloc, pr->nreloc);
}

#define DOUTU535_MARK (1u << 31)

/* DOUTU word 0 (PDS.md): the code base register (pixel 0-9 at the pixel heap +
 * n*512K, vertex 10+: from the device's heap layout), the offset in its window,
 * temporaries in fours */
static uint32_t
doutu_w0(struct sgxws_ctx *c, uint32_t va, bool vertex, uint32_t temps)
{
   uint32_t off = usse_heap_off(c, va, vertex);

   /* SGX535 (no USE_UNLIMITED_PHASES; DDK sgxdefs.h): CBASE b0-3, COFF (off
    * 18:15) b4-7, EXE (off/16) b8-18, PDSDMADEPENDENCY b21. Its temporaries
    * go in word 1 b27-31 / word 2 b0-3: kept here in b22-30 (DOUTU535_MARK)
    * until pds_emit moves them (pds_fix535) */
   if (c->dev->core->forms == SGX_FORMS_535)
      return ((off >> USSE_WINDOW_SHIFT) + c->dev->usse_base_index[vertex]) |
             ((off >> 11) & 0xf0) | ((off << 4) & 0x7ff00) | 1u << 21 |
             DOUTU535_MARK | (MIN2(temps, 0x1ff) << 22);
   return sgx_pds_doutu_w0(&(struct sgx_pds_doutu){
      .base = (off >> USSE_WINDOW_SHIFT) + c->dev->usse_base_index[vertex],
      .offset = off & USSE_WINDOW_MASK,
      .temps4 = (temps + 3) >> 2,
   });
}

/* DOUTU word 1 of a pixel task (PDS.md) */
static uint32_t
doutu_w1_pixel(bool iterations, bool samples)
{
   return sgx_pds_doutu_w1(&(struct sgx_pds_doutu){.pixel = true,
                                                   .iterations = iterations,
                                                   .samples = samples});
}

/* LIMM rN, #v (ISA.md) */
static void
usse_limm(uint32_t *w, uint32_t v, uint32_t reg)
{
   w[0] = (v & 0x1fffff) | reg << 21;
   w[1] = 0xfca00000 | ((v >> 21) & 0x1f) << 4 | (v >> 26) << 12;
}

/* ------------------------------------------------------------------ PDS */

struct pds {
   uint32_t ds0[64], ds1[64];
   unsigned n0, n1; /* words used in each data store */
   uint32_t code[64];
   unsigned nc;
   /* each DOUTU's words 0-2 as DS word ids (pds_doutu; SGX535 fixup) */
   uint8_t du[8][3];
   unsigned ndu;
};

#define SGXWS_PDS_MEMO 4
struct sgxws_pds_memo {
   struct {
      struct pds p;
      uint32_t va, rows;
   } e[SGXWS_PDS_MEMO];
   unsigned n, next;
};

static void
memo_reset(struct sgxws_pds_memo *m)
{
   m->n = m->next = 0;
}

/* The instructions, through the PDS encoder (src/sgx/pds). */
#define DOUTI SGX_PDS_DOUTI
#define DOUTD SGX_PDS_DOUTD
#define DOUTT SGX_PDS_DOUTT
#define DOUTU SGX_PDS_DOUTU
#define DOUTA SGX_PDS_DOUTA
enum {
   MV,
   MV_X,
   MV_CC3
}; /* always; .x2.s27 (DOUTD adds word 2); the vertex-fetch DOUTU */
#define DS0 SGX_PDS_DS0
#define DS1 SGX_PDS_DS1
#define IN  SGX_PDS_IN

/* MOVS (DOUT): r1 = DS0 pair row, r2 = DS1 pair row; selects 0 s1.lo, 1 s1.hi,
 * 2 s2.lo, 3 s2.hi */
static uint32_t
pds_movs_encode(unsigned form, unsigned r1, unsigned r2, unsigned a, unsigned b,
                unsigned c, unsigned d, enum sgx_pds_dout dest)
{
   return sgx_pds_encode(&(struct sgx_pds_instr){
      .opc = SGX_PDS_OPC_MOVS,
      .cc = form == MV_CC3 ? SGX_PDS_CC_3 : SGX_PDS_CC_ALWAYS,
      .x2 = form == MV_X,
      .s27 = form == MV_X,
      .dest = dest,
      .r1 = r1,
      .r2 = r2,
      .sel = {a, b, c, d},
   });
}

/* every draw's PDS programs are a few MOVS forms, so each thread keeps the
 * words it encoded (the encoder walks the instruction description) */
static uint32_t
pds_movs(unsigned form, unsigned r1, unsigned r2, unsigned a, unsigned b,
         unsigned c, unsigned d, enum sgx_pds_dout dest)
{
   static _Thread_local struct {
      uint32_t key, word;
   } cache[64];
   uint32_t key;

   if (form > 3 || r1 > 63 || r2 > 63 || (a | b | c | d) > 3 || dest > 15)
      return pds_movs_encode(form, r1, r2, a, b, c, d, dest);
   key = 1u << 31 | form << 24 | r1 << 18 | r2 << 12 | a << 10 | b << 8 |
         c << 6 | d << 4 | dest;
   unsigned h = (key ^ key >> 7 ^ key >> 13) & 63;

   if (cache[h].key != key) {
      cache[h].word = pds_movs_encode(form, r1, r2, a, b, c, d, dest);
      cache[h].key = key;
   }
   return cache[h].word;
}

/* dst = src1 op src2: add, mul16, and, or, xor, op0xd.s1 */
static uint32_t
pds_alu(enum sgx_pds_opc op, struct sgx_pds_reg src1, struct sgx_pds_reg src2,
        struct sgx_pds_reg dst)
{
   return sgx_pds_encode(&(struct sgx_pds_instr){.opc = op,
                                                 .cc = SGX_PDS_CC_ALWAYS,
                                                 .dst = dst,
                                                 .src1 = src1,
                                                 .src2 = src2});
}

static uint32_t
pds_shl(struct sgx_pds_reg src, unsigned n, struct sgx_pds_reg dst)
{
   return sgx_pds_encode(&(struct sgx_pds_instr){.opc = SGX_PDS_OPC_SHL,
                                                 .cc = SGX_PDS_CC_ALWAYS,
                                                 .dst = dst,
                                                 .src1 = src,
                                                 .amount = n});
}

/* p0 = src == 0 */
static uint32_t
pds_tst(struct sgx_pds_reg src)
{
   bool ds1 = src.file == SGX_PDS_FILE_DS1;

   return sgx_pds_encode(&(struct sgx_pds_instr){
      .opc = ds1 ? SGX_PDS_OPC_TST_S2 : SGX_PDS_OPC_TST,
      .cc = SGX_PDS_CC_ALWAYS,
      .src1 = ds1 ? (struct sgx_pds_reg){0} : src,
      .src2 = ds1 ? src : (struct sgx_pds_reg){0},
   });
}

static uint32_t
pds_bra_p0(unsigned target)
{
   return sgx_pds_encode(&(struct sgx_pds_instr){.opc = SGX_PDS_OPC_BRA,
                                                 .cc = SGX_PDS_CC_P0,
                                                 .target = target});
}

static uint32_t
pds_halt(void)
{
   return sgx_pds_encode(&(struct sgx_pds_instr){.opc = SGX_PDS_OPC_HALT,
                                                 .cc = SGX_PDS_CC_ALWAYS});
}

static void
pds_d0(struct pds *p, unsigned i, uint32_t v)
{
   p->ds0[i] = v;
   if (i + 1 > p->n0)
      p->n0 = i + 1;
}

static void
pds_d1(struct pds *p, unsigned i, uint32_t v)
{
   p->ds1[i] = v;
   if (i + 1 > p->n1)
      p->n1 = i + 1;
}

#define CODE(p, w) ((p)->code[(p)->nc++] = (w))

/* A DOUTU: the MOVS, and which DS words it sends as words 0-2 (selects 0
 * s1.lo, 1 s1.hi, 2 s2.lo, 3 s2.hi; rows past the 64-word stores are not DS) */
#define DU_NONE 0xff
static uint8_t
du_word(unsigned r1, unsigned r2, unsigned sel)
{
   unsigned r = sel & 2 ? r2 : r1, w = 2 * r + (sel & 1);

   return w < 64 ? (sel & 2 ? 0x40 : 0) | w : DU_NONE;
}

static void
pds_doutu(struct pds *p, unsigned form, unsigned r1, unsigned r2, unsigned a,
          unsigned b, unsigned c, unsigned d)
{
   CODE(p, pds_movs(form, r1, r2, a, b, c, d, DOUTU));
   if (p->ndu < ARRAY_SIZE(p->du)) {
      p->du[p->ndu][0] = du_word(r1, r2, a);
      p->du[p->ndu][1] = du_word(r1, r2, b);
      p->du[p->ndu][2] = du_word(r1, r2, c);
      p->ndu++;
   }
}

static uint32_t *
du_ptr(struct pds *p, uint8_t id)
{
   uint32_t *ds = id & 0x40 ? p->ds1 : p->ds0;
   unsigned *n = id & 0x40 ? &p->n1 : &p->n0, w = id & 0x3f;

   if (w + 1 > *n) {
      for (unsigned k = *n; k <= w; k++)
         ds[k] = 0;
      *n = w + 1;
   }
   return &ds[w];
}

/* SGX535: each DOUTU whose word 0 came from doutu_w0 gets its temporaries in
 * word 1 b27-31 (the whole word: the 545's word 1 bits mean other things) and
 * word 2 b0-3; and DOUTU word 2 is never read from outside the data */
static void
pds_fix535(struct pds *p)
{
   for (unsigned i = 0; i < p->ndu; i++) {
      const uint8_t *u = p->du[i];
      uint32_t *w0, t;

      if (u[0] == DU_NONE)
         continue;
      w0 = du_ptr(p, u[0]);
      if (!(*w0 & DOUTU535_MARK))
         continue;
      t = (*w0 >> 22) & 0x1ff;
      *w0 &= ~(DOUTU535_MARK | 0x1ffu << 22);
      if (u[1] != DU_NONE && u[1] != u[0])
         /* (OR: word 1 may carry other bits, a discard's 0x010000c1) */
         *du_ptr(p, u[1]) = (*du_ptr(p, u[1]) & ~(0x1fu << 27)) | (t & 0x1f) << 27;
      if (u[2] != DU_NONE && u[2] != u[0] && u[2] != u[1])
         *du_ptr(p, u[2]) |= (t >> 5) & 0xf;
   }
   if (p->n1 < 2) {
      for (unsigned k = p->n1; k < 2; k++)
         p->ds1[k] = 0;
      p->n1 = 2;
   }
}

/* Lay a program out as 16-byte rows (DS0 DS0 DS1 DS1), code after. */
static uint32_t
pds_emit(struct sgxws_ring *r, const struct pds *p, uint32_t *rows_out)
{
   uint32_t rows = ((p->n0 > p->n1 ? p->n0 : p->n1) + 1) / 2;
   struct sgxws_pds_memo *mm = r->memo;
   struct sgxws_ptr m;
   struct pds q;

   if (r->ds535) {
      /* SGX535: the data store interleaves DS0/DS1 by 8 words (Apple's
       * IMGSGX535 programs: ds0[k] at (k/8)*16 + k%8, ds1[k] at (k/8)*16 + 8
       * + k%8), the size in 16-byte rows over that layout, code after */
      uint32_t words = 0;

      q = *p;
      pds_fix535(&q);
      p = &q;
      if (p->n0)
         words = (p->n0 - 1) / 8 * 16 + (p->n0 - 1) % 8 + 1;
      words = MAX2(words, (p->n1 - 1) / 8 * 16 + 8 + (p->n1 - 1) % 8 + 1);
      rows = (words + 3) / 4;
   }

   /* a program this slot already holds: its address again (draws that
    * differ in their vertex data only share one TA state) */
   if (mm) {
      for (unsigned i = 0; i < mm->n; i++) {
         const struct pds *q = &mm->e[i].p;

         if (q->n0 == p->n0 && q->n1 == p->n1 && q->nc == p->nc &&
             !memcmp(q->ds0, p->ds0, p->n0 * 4) &&
             !memcmp(q->ds1, p->ds1, p->n1 * 4) &&
             !memcmp(q->code, p->code, p->nc * 4)) {
            if (rows_out)
               *rows_out = mm->e[i].rows;
            return mm->e[i].va;
         }
      }
   }
   m = ring_alloc(r, rows * 16 + p->nc * 4, PDS_ALIGN);
   if (SGX_ENV("SGX_DUMP_PDS")) {
      fprintf(stderr, "PDS %08x rows %u ds0", m.va, rows);
      for (unsigned k = 0; k < p->n0; k++) fprintf(stderr, " %08x", p->ds0[k]);
      fprintf(stderr, " | ds1");
      for (unsigned k = 0; k < p->n1; k++) fprintf(stderr, " %08x", p->ds1[k]);
      fprintf(stderr, " | code");
      for (unsigned k = 0; k < p->nc; k++) fprintf(stderr, " %08x", p->code[k]);
      fprintf(stderr, "\n");
   }

   if (r->ds535) {
      memset(m.p, 0, rows * 16);
      for (uint32_t k = 0; k < p->n0; k++)
         m.p[k / 8 * 16 + k % 8] = p->ds0[k];
      for (uint32_t k = 0; k < p->n1; k++)
         m.p[k / 8 * 16 + 8 + k % 8] = p->ds1[k];
   } else {
      for (uint32_t i = 0; i < rows; i++) {
         m.p[4 * i + 0] = p->ds0[2 * i];
         m.p[4 * i + 1] = p->ds0[2 * i + 1];
         m.p[4 * i + 2] = p->ds1[2 * i];
         m.p[4 * i + 3] = p->ds1[2 * i + 1];
      }
   }
   memcpy(m.p + 4 * rows, p->code, p->nc * 4);
   if (rows_out)
      *rows_out = rows;
   if (r->ds535 && SGX_ENV("SGX535_TRACE")) {
      fprintf(stderr, "pds @%08x rows %u code %u:", m.va, rows, p->nc);
      for (uint32_t i = 0; i < rows * 4 + p->nc; i++)
         fprintf(stderr, " %08x", m.p[i]);
      fputc('\n', stderr);
   }
   if (mm) {
      unsigned i = mm->n < SGXWS_PDS_MEMO ? mm->n++ : mm->next++ % SGXWS_PDS_MEMO;

      mm->e[i].p = *p;
      mm->e[i].va = m.va;
      mm->e[i].rows = rows;
   }
   return m.va;
}


/* the clear's DOUTI: iterate the colour, 4 components, the last plain iteration
 * [D] */
static const struct sgx_pds_douti clear_douti = {
   .src = 0x20,
   .comps = 4,
   .iterate = true,
   .last_iter = true,
};

/* TA/3D state word for a pixel PDS program */
static uint32_t
pds_word(struct sgxws_ctx *c, uint32_t va, uint32_t rows)
{
   uint32_t w;

   sgx_pack(&w, TA_STATE_PDS_PROGRAM, pds)
   {
      pds.data_rows = rows;
      pds.offset = (va - c->dev->heap_base[H_PDSPIXEL]) >> 4;
   }
   return w;
}

/* TA/3D PDS word 1: the primary attributes in units of 4 dwords, the
 * secondary attribute dwords, b25-28 */
static uint32_t
pds_sizeinfo(uint32_t units, uint32_t sec_dwords, uint32_t b25_28)
{
   uint32_t w;

   sgx_pack(&w, TA_STATE_PDS_SIZEINFO, si)
   {
      si.primary_units = units;
      si.secondary_size = (sec_dwords + 3) >> 2;
      si.unknown_25_28 = b25_28;
   }
   return w;
}

/*
 * pixel program (PDS.md, program forms): DOUTU, then per iterated
 * input a DOUTI, and after a sampling DOUTI the DOUTT with the texture's four
 * words. A DOUTI takes its word from the high half of a DS1 pair (the first
 * shares DS1 pair 0 with the DOUTU) and a zero DS0 pair; a DOUTT takes T0, T1
 * from a DS1 pair and T2, T3 from a DS0 pair, as the background object's does.
 */
/*
 * SGX535 DOUTI (one word; Apple's IMGSGX535, iOS captures in capall):
 * b0-3 texture issue (0xf none), b8 texture last issue, b11-15 the set the
 * USE gets (0-9 texcoord sets, 0x14 the vertex colour, 0x1f none), b22-25
 * component mask, b26-27 the 545 builder's b25-26 (3 from GL, 0 for the
 * colour), b29 F16 (mediump). Seen: colour 0x03c0a00f, set 0 F16 vec4
 * 0x2fc0000f, texture 0x0c00f900, background 0x0000f800.
 */
/* SGX535 DOUTI (iOS captures capall, capall2): b12-15 the set the USE gets
 * (0-9 texcoord sets, 10 the vertex colour, 15 none: the clear's 0x03c0a00f,
 * vary2's 0x2dc0000f / 0x2fc0100f [HW: b12 set in the first moved v1 to v2]),
 * b11 with a sample in the same DOUTI (vartex 0x2fc00901, tex_two 0x2f400900),
 * b22-25 component mask, b26-27 the 545 builder's b25-26, b29 F16; b0-3 a
 * sample's coordinate set (tex2ind 0x0c00f101 / 0x0c00f900), b8 with a sample */
static uint32_t
douti535_tex(const struct sgx_pds_douti *i, unsigned unused)
{
   uint32_t w = 0;
   bool it = i->iterate && i->src != 0x24;

   /* Field model from the captures (2026-12-11 re-read): b0-3 sample set,
    * b8 sample, b11 LAST SAMPLE (tex2ind: only the 2nd DOUTI has it),
    * b12-15 iterated set (0xf none, 10 colour), b22-23 comps - 1, b24
    * iterate, b25 LAST ITERATION (vary2: 0x2dc0000f then 0x2fc0100f),
    * b26-27 the 545's b25-26, b29 F16. The old encoder took b22-25 as a
    * mask, so every DOUTI said "last iteration". SGX535_DOUTI_OLD=1 = old. */
   if (SGX_OPT_BOOL("SGX535_DOUTI_OLD", false)) {
      if (i->sample_set)
         w |= ((i->sample_set - 1u) & 0xf) | 1u << 8 | 3u << 26;
      else
         w |= 0xf;
      if (it) {
         uint32_t set = i->src == 0x20 ? 10 : i->src ? i->src - 1u : 0;

         w |= (set & 0xf) << 12 | (i->sample_set ? 1u << 11 : 0) |
              ((1u << MAX2(MIN2(i->comps, 4), 1)) - 1) << 22 |
              (uint32_t)(i->b25_26 & 3) << 26 | (i->prec1 ? 1u << 29 : 0);
      } else {
         w |= 0x1fu << 11; /* nothing to the USE */
      }
      return w;
   }
   (void)unused;
   if (i->sample_set)
      w |= ((i->sample_set - 1u) & 0xf) | 1u << 8 | 3u << 26 |
           (i->last_sample ? 1u << 11 : 0);
   else
      w |= 0xf;
   if (it) {
      /* the depth plane (0x22) is set 14 (Apple's discard: 0x0f80e00f) */
      uint32_t set = i->src == 0x20 ? 10 : i->src == 0x22 ? 14 : i->src ? i->src - 1u : 0;

      w |= (set & 0xf) << 12 |
           (uint32_t)(MAX2(MIN2(i->comps, 4), 1) - 1) << 22 | 1u << 24 |
           (i->last_iter ? 1u << 25 : 0) |
           (uint32_t)(i->b25_26 & 3) << 26 | (i->prec1 ? 1u << 29 : 0);
   } else {
      w |= 0xfu << 12; /* nothing to the USE */
   }
   return w;
}

static uint32_t
douti535(const struct sgx_pds_douti *i)
{
   return douti535_tex(i, 0);
}

/* SGX535 TSP word 0: per texcoord set a mask, b0 x/y, b1 z, b2 w (Apple:
 * vec4 7, vec2 1), from the 545's sizes (1-3 components, 5 for 4) */
static uint32_t
tsp535(uint32_t sizes)
{
   uint32_t w = 0;

   for (unsigned k = 0; k < 10; k++) {
      uint32_t n = (sizes >> (3 * k)) & 7;

      if (n)
         w |= (n >= 5 ? 7u : n == 3 ? 3u : 1u) << (3 * k);
   }
   return w;
}

static uint32_t
pds_pixel(struct sgxws_ctx *c, uint32_t task_w0, uint32_t task_w1,
          const struct sgx_pds_douti *douti, const uint8_t *douti_tex,
          const uint32_t *t3_clr, const uint32_t *t3_set, unsigned n_douti,
          const uint32_t (*tex)[4], uint32_t *rows)
{
   struct pds p = {0};
   unsigned d0 = 1, d1 = 1;

   if (c->dev->core->forms == SGX_FORMS_535 && n_douti) {
      if (n_douti == 1 && !douti[0].sample_set) {
         /* Apple's iterated pixel program (iOS capture capall/varying):
          * ds0 {DOUTU w0 | b19 (iterations), w1}, ds1 {w2 0x20, DOUTI},
          * code 07000365 (DOUTU) 070418a2 (DOUTI) af000000 */
         pds_d0(&p, 0, (task_w0 & ~(1u << 21)) | 1u << 19);
         pds_d0(&p, 1, 0);
         pds_d1(&p, 0, 0x20);
         pds_d1(&p, 1, douti535(&douti[0]));
         CODE(&p, 0x07000365);
         CODE(&p, 0x070418a2);
         CODE(&p, pds_halt());
         p.du[0][0] = 0, p.du[0][1] = 1, p.du[0][2] = 0x40, p.ndu = 1;
         return pds_emit(&c->pds_pix, &p, rows);
      }
      if (SGX_ENV("SGX535_APPLE2") && n_douti == 2 && !douti[0].sample_set &&
          !douti[1].sample_set && douti[0].src != 0x24 && douti[1].src != 0x24) {
         /* Apple's two iterations (iOS capture capall2/vary2): ds0 {DOUTU
          * w0 | b19, w1, DOUTI 2, 0}, ds1 {w2 0x20, DOUTI 1}; code 07000365
          * 070418a2 (sends ds1[1], ds0[2]: both controls) 07042362 (ds0[2]) */
         unsigned pa1 = douti[0].src == 0x20 ? 1
                        : douti[0].prec1 ? (douti[0].comps + 1) / 2
                                         : douti[0].comps;

         pds_d0(&p, 0, (task_w0 & ~(1u << 21)) | 1u << 19);
         pds_d0(&p, 1, 0);
         pds_d0(&p, 2, douti535_tex(&douti[1], pa1) ^
                          (uint32_t)SGX_OPT_NUM("SGX535_DOUTI2_XOR", 0));
         pds_d0(&p, 3, 0);
         pds_d1(&p, 0, 0x20);
         pds_d1(&p, 1, douti535_tex(&douti[0], 0) ^
                          (uint32_t)SGX_OPT_NUM("SGX535_DOUTI1_XOR", 0));
         CODE(&p, 0x07000365);
         CODE(&p, 0x070418a2);
         CODE(&p, 0x07042362);
         CODE(&p, pds_halt());
         p.du[0][0] = 0, p.du[0][1] = 1, p.du[0][2] = 0x40, p.ndu = 1;
         return pds_emit(&c->pds_pix, &p, rows);
      }
      if (n_douti == 1 && douti[0].sample_set && douti_tex && douti_tex[0] &&
          tex) {
         /* Apple's textured pixel program (iOS capture capall/tex_*): ds0
          * {DOUTU w0 | b20 (samples), w1, T0, T1}, ds1 {w2 0x20, DOUTI, T2,
          * 0}; DOUTI 0x0c00f900 = a sample at set 0's coordinates (b0-3 the
          * set), b8, nothing to the USE (0x1f), b26-27 3; code 07000365
          * 070418a2 07042364 (DOUTT) af000000. The texture words are the
          * 545's (tex.xml) */
         const uint32_t *t = tex[douti_tex[0] - 1];

         /* a sample merged into an iteration (vartex, Apple 0x2fc00901): the
          * encoder's word, DOUTU w0 b19 too; a pure sample: Apple's word */
         bool it0 = douti[0].iterate && douti[0].src != 0x24;

         pds_d0(&p, 0, (task_w0 & ~(1u << 21)) | 1u << 20 | (it0 ? 1u << 19 : 0));
         pds_d0(&p, 1, 0);
         pds_d0(&p, 2, t[0]);
         pds_d0(&p, 3, t[1]);
         pds_d1(&p, 0, 0x20);
         pds_d1(&p, 1, it0 ? douti535(&douti[0])
                           : 0x0c00f900u | ((douti[0].sample_set - 1u) & 0xf));
         pds_d1(&p, 2, t[2]);
         pds_d1(&p, 3, 0);
         CODE(&p, 0x07000365);
         CODE(&p, 0x070418a2);
         CODE(&p, 0x07042364);
         CODE(&p, pds_halt());
         p.du[0][0] = 0, p.du[0][1] = 1, p.du[0][2] = 0x40, p.ndu = 1;
         return pds_emit(&c->pds_pix, &p, rows);
      }
   }
   /* SGX535, any other mix: the 545's program (its code words are Apple's:
    * 07000365, 070418a2, ...) with the 535's one-word DOUTIs where the 545
    * has its word 0, nothing where it has word 1, T3 0 (Apple's), and DOUTU
    * word 0 b19 (iterations) / b20 (samples) [untested past one input] */
   bool f535 = c->dev->core->forms == SGX_FORMS_535;
   unsigned ntex = 0;
   uint32_t dw[16];

   if (f535) {
      bool iter = false, smp = false;

      unsigned pa = 0, nset = 0;

      for (unsigned i = 0; i < n_douti && i < 16; i++) {
         bool it = douti[i].iterate && douti[i].src != 0x24;

         iter |= it;
         smp |= douti[i].sample_set != 0;
         dw[i] = douti535_tex(&douti[i], pa);
         nset += it;
         /* the registers it fills (the 545 pa layout, sgx_program.c) */
         pa += douti[i].sample_set ? 1
               : douti[i].src == 0x20 ? 1
               : douti[i].prec1 ? (douti[i].comps + 1) / 2
                                : douti[i].comps;
         ntex += douti[i].sample_set && douti_tex && douti_tex[i];
      }
      /* bring-up: SGX535_DOUTI_LAST=n sets b<n> in the last DOUTI,
       * SGX535_DOUTI_MORE=n in the others */
      int lb = SGX_OPT_NUM("SGX535_DOUTI_LAST", -1),
          mb = SGX_OPT_NUM("SGX535_DOUTI_MORE", -1);
      for (unsigned i = 0; i < n_douti && i < 16; i++) {
         if (i + 1 == n_douti && lb >= 0)
            dw[i] |= 1u << lb;
         if (i + 1 < n_douti && mb >= 0)
            dw[i] |= 1u << mb;
      }
      if (SGX_ENV("SGX_DUMP_USSE"))
         for (unsigned i = 0; i < n_douti && i < 16; i++)
            fprintf(stderr, "DOUTI %u: %08x (src %x comps %u last %d)\n", i, dw[i],
                    douti[i].src, douti[i].comps, douti[i].last_iter);
      task_w0 = (task_w0 & ~(1u << 21)) | (iter ? 1u << 19 : 0) | (smp ? 1u << 20 : 0);
      /* a discarding program (it iterates the depth plane): Apple's DOUTU
       * word 1 0x010000c1 (iOS capture capall2/discard); else 0 */
      bool plane = false;
      for (unsigned i = 0; i < n_douti; i++)
         plane |= douti[i].iterate && douti[i].src == 0x22;
      task_w1 = 0;
      if (plane) {
         task_w1 = 0x01000000 | 1;
         for (unsigned i = 0; i < MIN2(c->disc535_n, ARRAY_SIZE(c->disc535_va)); i++)
            if (c->disc535_va[i] == c->pix535_code_va)
               task_w1 |= c->disc535_pc[i]; /* (even: b0 stays the enable, Apple 0xc0 | 1) */
         task_w1 = (uint32_t)SGX_OPT_NUM("SGX535_DISC_W1", task_w1);
      }
   }
   pds_d0(&p, 0, task_w0);
   pds_d0(&p, 1, task_w1);
   /* DOUTU word 2: 0x20 in every Apple 535 pixel program (vary2, discard) */
   pds_d1(&p, 0, f535 ? (uint32_t)SGX_OPT_NUM("SGX535_DOUTU_W2", 0x20) : 0);
   pds_d1(&p, 1, n_douti ? (f535 ? dw[0] : sgx_pds_douti_w0(&douti[0])) : 0);
   pds_doutu(&p, MV, 0, 0, 0, 1, 2, 3);
   for (unsigned i = 0; i < n_douti; i++) {
      unsigned r1 = d0++, r2 = 0;

      if (i) {
         r2 = d1++;
         pds_d1(&p, 2 * r2, 0);
         pds_d1(&p, 2 * r2 + 1, f535 ? dw[i] : sgx_pds_douti_w0(&douti[i]));
      }
      pds_d0(&p, 2 * r1, f535 ? 0 : sgx_pds_douti_w1(&douti[i]));
      pds_d0(&p, 2 * r1 + 1, 0);
      CODE(&p, pds_movs(MV, r1, r2, 3, 0, 1, 1, DOUTI));
      if (douti_tex && douti_tex[i] && tex) {
         const uint32_t *t = tex[douti_tex[i] - 1];
         unsigned a = d1++, b = d0++;

         pds_d1(&p, 2 * a, t[0]);
         pds_d1(&p, 2 * a + 1, t[1]);
         pds_d0(&p, 2 * b, t[2]);
         pds_d0(&p, 2 * b + 1, f535 ? 0 : (t[3] & ~t3_clr[i]) | t3_set[i]);
         CODE(&p, pds_movs(MV, b, a, 2, 3, 0, 1, DOUTT));
      }
   }
   CODE(&p, pds_halt());
   return pds_emit(&c->pds_pix, &p, rows);
}

/* secondary/state program (PDS.md, program forms): an optional DOUTD
 * of n dwords, then a task */
static uint32_t
pds_secondary(struct sgxws_ring *r, uint32_t src, uint32_t dma_ctrl,
              uint32_t task_w0, uint32_t task_w1, uint32_t *rows)
{
   struct pds p = {0};

   if (src) {
      pds_d0(&p, 0, src);
      pds_d0(&p, 1, dma_ctrl);
      pds_d1(&p, 0, 0);
      pds_d0(&p, 2, task_w0);
      pds_d0(&p, 3, task_w1);
      CODE(&p, pds_movs(MV, 0, 0x18, 0, 1, 0, 1, DOUTD));
      pds_doutu(&p, MV, 1, 0, 0, 1, 2, 2);
   } else {
      pds_d0(&p, 0, task_w0);
      pds_d0(&p, 1, task_w1);
      pds_doutu(&p, MV, 0, 0, 0, 1, 2, 2);
   }
   CODE(&p, pds_halt());
   return pds_emit(r, &p, rows);
}

/* DOUTD control: dwords, attribute register, b22-24 [G], b25 = secondary
 * attributes [G] */
static uint32_t
dma_ctrl(const struct sgxws_ctx *c, uint32_t dwords, uint32_t reg,
         uint32_t kind, int secondary)
{
   /* SGX535 DOUTD word 1 (DDK sgxdefs.h, non-543/545): BSIZE-1 b0-3 (16
    * dwords a line), BLINES-1 b4-7, AO b8-18, INSTR b19-20, STRIDE b21-29,
    * STYPE b30; Apple's 32-dword SA load is 0x01e0001f (2 lines x 16) */
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* lines of 16 when there is more than one (Apple's): the destination
       * steps by 16 registers a line, so 2 x 13 put the second line 3
       * registers high (a mat4 uniform drew nothing) [HW]; the last line
       * reads a few words past the data, which the ring has */
      uint32_t lines = (dwords + 15) / 16, b = lines > 1 ? 16 : dwords;

      reg >>= SGX_OPT_NUM("SGX535_AOSHIFT", 0);
      return (b - 1) | (lines - 1) << 4 | reg << 8 |
             (lines > 1 ? (b - 1) << 21 : 0);
   }
   return sgx_pds_doutd_ctrl(&(struct sgx_pds_doutd){.dwords = dwords,
                                                     .reg = reg,
                                                     .kind = kind,
                                                     .secondary = secondary});
}

/*
 * A secondary/state program for any amount of constants: one DOUTD per 16
 * dwords into consecutive secondary attributes, then the task.  b22-23 of
 * the DMA control word is (dwords-1) & 3 (10/11/12/25 dwords: 1/2/3/0), and
 * no captured DMA moves more than 25 dwords [D for the values, G for the
 * meaning].
 */
static uint32_t
pds_dma_task(struct sgxws_ctx *c, struct sgxws_ring *r, uint32_t src,
             uint32_t dwords, uint32_t task_w0, uint32_t task_w1,
             uint32_t *rows)
{
   const uint32_t chunk =
      SGX_OPT_NUM("SGX535_DMACHUNK", c->dev->core->dma_chunk_dwords);
   struct pds p = {0};
   unsigned row = 0;

   for (uint32_t off = 0; off < dwords; off += chunk, row++) {
      uint32_t n = dwords - off < chunk ? dwords - off : chunk;

      pds_d0(&p, 2 * row, src + off * 4);
      pds_d0(&p, 2 * row + 1, dma_ctrl(c, n, off, (n - 1) & 3, 1));
      CODE(&p, pds_movs(MV, row, 0x18, 0, 1, 0, 1, DOUTD));
   }
   pds_d1(&p, 0, 0);
   pds_d0(&p, 2 * row, task_w0);
   pds_d0(&p, 2 * row + 1, task_w1);
   pds_doutu(&p, MV, row, 0, 0, 1, 2, 2);
   CODE(&p, pds_halt());
   return pds_emit(r, &p, rows);
}

/* ------------------------------------------------------------------ device */

struct sgxws_dev *
sgxws_dev_create(int fd, const struct sgxws_dev_options *opts)
{
   const struct sgxws_dev_options none = {.dry_run = -1};
   struct sgxws_dev *d = NULL;
   drmVersionPtr v = drmGetVersion(fd);
   int e = -ENODEV;

   if (!opts)
      opts = &none;
   if (v && !strcmp(v->name, "powervr_sgx"))
      e = sgxws_powervr_sgx_dev_create(fd, opts, &d);
   if (e)
      mesa_loge("sgx: no SGX kernel driver on fd %d (%s): %d", fd,
                v ? v->name : "?", e);
   drmFreeVersion(v);
   if (e)
      return NULL;
   /* a core this winsys has a description of (sgx_core.h), or none */
   d->core = sgx_core_lookup(d->info.core_id, d->info.core_revision);
   if (!d->core) {
      mesa_loge(
         "sgx: SGX core id %#x revision %#x has no description (sgx_core.c)",
         d->info.core_id, d->info.core_revision);
      d->kif->dev_destroy(d);
      return NULL;
   }
   /* render-target limits the kernel didn't report: the core's */
   if (!d->info.rt_max_width) {
      d->info.rt_max_width = d->core->rt_max_width;
      d->info.rt_max_height = d->core->rt_max_height;
      d->info.rt_max_samples = d->core->rt_max_samples;
   }
   d->verbose = opts->verbose;
   d->flush_rt = opts->flush_rt;
   d->frame_gap_us = opts->frame_gap_us;
   d->state_always = opts->state_always;
   /* six: the next frame records while this one renders when a frame is
    * up to four renders (a game's two or three, plus a recorder's blit and
    * pack: Minecraft with capture went from 13 to 17 fps against four).
    * Each slot is ~20 MB of rings per context; SGX_SLOTS overrides (2-8).
    * docs/PERF.md */
   /* the SGX535's machines have 256-512 MB, much of it a RAM root: two slots
    * (~40 MB) */
   d->slots = opts->slots ? CLAMP(opts->slots, 2, SGXWS_MAX_SLOTS)
              : d->core->forms == SGX_FORMS_535 ? 2
                                                : 6;
   d->ta_split = d->kif->kick_ta ? opts->ta_split : 0;
   d->dry_run = opts->dry_run;

   drmDevicePtr dev = NULL;
   if (!drmGetDevice2(fd, 0, &dev)) {
      if (dev->bustype == DRM_BUS_PCI) {
         d->info.pci_vendor = dev->deviceinfo.pci->vendor_id;
         d->info.pci_device = dev->deviceinfo.pci->device_id;
      }
      drmFreeDevice(&dev);
   }
   return d;
}

void
sgxws_dev_destroy(struct sgxws_dev *d)
{
   d->kif->dev_destroy(d);
}

const struct sgxws_device_info *
sgxws_dev_info(const struct sgxws_dev *d)
{
   return &d->info;
}

/* ------------------------------------------------------------------ context */

#define IDX_COUNT 0x10000

static uint32_t clear_pds_masked(struct sgxws_ctx *c, unsigned wmask);

static void
ctx_free(struct sgxws_ctx *c)
{
   struct sgxws_ring *rings[] = {&c->pds_pix, &c->pds_vtx,     &c->gen,
                                 &c->vdm,     &c->eot_pool[0], &c->eot_pool[1]};

   for (unsigned i = 0; i < sizeof(rings) / sizeof(rings[0]); i++)
      sgxws_bo_free(c->dev, &rings[i]->bo);
   code_fini(c, &c->usse[0]);
   code_fini(c, &c->usse[1]);
   for (unsigned v = 0; v < 2; v++)
      sgxws_bo_free(c->dev, &c->code_hold[v]);
   free(c->pds_pix.memo);
   free(c->last_u);
   free(c->last_vsec);
   c->dev->kif->ctx_fini(c);
   free(c);
}

/* TA terminate (VDM type 6, PDS.md "DOUTA"): DOUTA (0x2000, 0), 3 x
 * (pa1, 0x100), then a state-emit task for the two attributes.  pa1 bounds
 * the region the terminate closes; (tile columns - 1) << 16 | (32-pixel rows
 * - 1) gives the DDK's 0x0016000e at 720x480 and covers every target tried.
 * A terminate smaller than the target (0x0016000e closes 1440x960) leaves the
 * tiles outside it unclosed: they are not drawn right, and the DPM counts
 * their pages in use after the render, 82 of a 2048x1200 scene's 153 every
 * render, until the TA's thresholds fire and the jobs time out
 * (docs/STATE.md) */
static uint32_t
terminate_prog(struct sgxws_ctx *c, uint32_t pa1)
{
   struct pds t = {0};
   uint32_t rows;

   if (c->dev->core->forms == SGX_FORMS_535) {
      /* Apple's 535 terminate (PDSGenerateTerminateStateProgram): the TACTL
       * header 0x2000 and the last ISP region (y tiles - 1) << 16 | (x tiles
       * - 1), 16x16 regions, into attributes, then a state emit of both */
      static const uint32_t code535[] = {0x07030346, 0x07070346, 0x07080345,
                                         0xaf000000};

      pds_d0(&t, 0, 0x2000);
      pds_d0(&t, 1, 0);
      pds_d0(&t, 2, pa1);
      pds_d0(&t, 3, 0x100);
      pds_d0(&t, 4, doutu_w0(c, c->state_emit[2], true, 0));
      pds_d0(&t, 5, 0);
      pds_d1(&t, 0, 0);
      for (unsigned i = 0; i < ARRAY_SIZE(code535); i++)
         CODE(&t, code535[i]);
      /* its DOUTU (code535[2]: s1 row 2) takes words 0, 1 from ds0[4], [5] */
      t.du[0][0] = 4, t.du[0][1] = 5, t.du[0][2] = 0x40, t.ndu = 1;
      return pds_emit(&c->pds_vtx, &t, &rows);
   }

   pds_d0(&t, 0, 0x2000);
   pds_d0(&t, 1, sgx_pds_douta_ctrl(&(struct sgx_pds_douta){.reg = 0}));
   pds_d0(&t, 2, pa1);
   pds_d0(&t, 3, sgx_pds_douta_ctrl(&(struct sgx_pds_douta){.reg = 1}));
   pds_d0(&t, 4, doutu_w0(c, c->state_emit[2], true, 0));
   pds_d0(&t, 5, 0);
   CODE(&t, pds_movs(MV, 0, 0x18, 0, 1, 2, 2, DOUTA));
   for (int i = 0; i < 3; i++)
      CODE(&t, pds_movs(MV, 1, 0x18, 0, 1, 2, 2, DOUTA));
   pds_doutu(&t, MV, 2, 0, 0, 1, 2, 2);
   CODE(&t, pds_halt());
   return pds_emit(&c->pds_vtx, &t, &rows);
}


/*
 * t4 (iPhone 4, 2026-12-13): per-slot ring sizes. A game's frame wants the big rings (general 16 MB,
 * PDS 2 MB a slot), but every GL process pays them: ~40 MB of RAM a context on the SGX535's 512 MB
 * phone (Android: SurfaceFlinger, system_server, SystemUI, every app) -> CREATE_BO -ENOMEM. A ring
 * that fills submits the frame so far and waits, so small rings stay correct. SGX535 default:
 * general 2 MB, PDS 512 KB a slot; SGX_RING_GEN_KB / SGX_RING_PDS_KB override.
 */
static uint32_t
ring_gen_slot(const struct sgxws_dev *d)
{
   const char *e = SGX_ENV("SGX_RING_GEN_KB");
   if (e && atoi(e) > 0)
      return (uint32_t)atoi(e) << 10;
   return d->core && d->core->forms == SGX_FORMS_535 ? 0x200000 : 0x1000000;
}

static uint32_t
ring_pds_slot(const struct sgxws_dev *d)
{
   const char *e = SGX_ENV("SGX_RING_PDS_KB");
   if (e && atoi(e) > 0)
      return (uint32_t)atoi(e) << 10;
   return d->core && d->core->forms == SGX_FORMS_535 ? 0x80000 : 0x200000;
}

struct sgxws_ctx *
sgxws_ctx_create(struct sgxws_dev *d, int priority)
{
   struct sgxws_ctx *c = calloc(1, sizeof(*c));
   uint32_t rows;
   struct sgxws_ptr p;
   struct pds t = {0};

   if (!c)
      return NULL;
   c->dev = d;
   c->priority = priority;
   c->slots = d->slots;
   /* the kernel side first: under services, the kernel-data and sync
    * allocations come before the rings */
   if (d->kif->ctx_init(c)) {
      free(c);
      return NULL;
   }

   c->usse[0].heap = H_PIXSHADER;
   c->usse[1].heap = H_VTXSHADER;
   if (/* the frame rings hold a whole frame of a game (~1500 draws, ~100K
        * vertices): a ring that fills submits the frame so far and waits for
        * it (heaps: PDS pixel 32 MB, PDS vertex 28 MB, general 2.8 GB) */
       ring_init(d, &c->pds_pix, H_PDSPIXEL, 0x40000 + d->slots * ring_pds_slot(d)) ||
       ring_init(d, &c->pds_vtx, H_PDSVERTEX, 0x40000 + d->slots * ring_pds_slot(d)) ||
       ring_init(d, &c->gen, H_GENERAL, 0x80000 + d->slots * ring_gen_slot(d)) ||
       ring_init(d, &c->vdm, H_GENERAL, d->slots * 0x80000 + 0x1000) ||
       ring_init(d, &c->eot_pool[0], H_PIXSHADER,
                 SGXWS_EOT_CACHE * 0x80 + 0x100) ||
       ring_init(d, &c->eot_pool[1], H_PIXSHADER,
                 SGXWS_EOT_CACHE * 0x80 + 0x100))
      goto fail;
   /* (without it, every draw's pixel programs anew) */
   if (!d->state_always)
      c->pds_pix.memo = calloc(1, sizeof(*c->pds_pix.memo));

   /* SGX_CODE_WINDOW=n: program code starts in window n of each USSE heap,
    * to test code past the first window (the space below it is held) */
   unsigned skip = SGX_OPT_NUM("SGX_CODE_WINDOW", 0);
   for (unsigned v = 0; skip && v < 2; v++) {
      enum sgx_heap heap = v ? H_VTXSHADER : H_PIXSHADER;

      if (sgxws_bo_alloc_heap(d, &c->code_hold[v], heap, 0x1,
                              (skip << USSE_WINDOW_SHIFT) - SGXWS_CODE_CHUNK,
                              SGXWS_CODE_CHUNK))
         mesa_logw("sgx: SGX_CODE_WINDOW=%u: no room to hold", skip);
   }

   /* fixed USSE programs */
   char err[160];
   bool f535 = d->core->forms == SGX_FORMS_535;
   if (!(f535 ? sgx_fixed_progs_build_535
              : sgx_fixed_progs_build)(&c->fixed, err, sizeof(err))) {
      mesa_loge("sgx: %s", err);
      goto fail;
   }
   c->empty_v = usse_load(c, &c->fixed.empty, true);
   c->empty_p = usse_load(c, &c->fixed.empty, false);
   c->copy_fs = usse_load(c, &c->fixed.copy_fs, false);
   c->clear_vs = usse_load(c, &c->fixed.clear_vs, true);
   c->vpgen_vs = usse_load(c, &c->fixed.vpgen_vs, true);
   c->pe_ptoff = usse_load(c, &c->fixed.pe_ptoff, false);
   c->pe_emit = usse_load(c, &c->fixed.pe_emit, false);
   if (f535) {
      /* no phases: a pixel secondary task without code of its own is the
       * empty task (Apple's uniform-colour secondary; sgxgen) */
      c->sec_wait = c->empty_p;
      /* the background: a constant colour, limm o0, #0 [end] (sgxgen's working
       * clear). TODO: reload the old contents (the 545's DOUTI/DOUTT copy)
       * once the 535 texture words are in */
      /* SGX535_BG=0xAARRGGBB: another colour (bring-up diagnosis) */
      uint32_t bg = SGX_OPT_NUM("SGX535_BG", 0);
      uint32_t w[4] = {bg & 0x1fffff,
                       0xfca00000 | ((bg >> 21) & 0x1f) << 4 | (bg >> 26) << 12 |
                          1 /* o bank */ | 0x40000 /* end */,
                       0, 0xf8000140};
      /* SGX535_BGPROG=HI:LO: the background's first instruction instead
       * (bring-up probes, e.g. mov o0, cN [end] reads a hardware constant) */
      /* a list HI:LO,HI:LO,... (the last one with [end]) */
      const char *bp = SGX_ENV("SGX535_BGPROG");
      uint32_t pw[2 * 32];
      unsigned pn = 0;

      while (bp && strchr(bp, ':') && pn < 32) {
         pw[2 * pn + 1] = strtoul(bp, NULL, 16);
         pw[2 * pn] = strtoul(strchr(bp, ':') + 1, NULL, 16);
         pn++;
         bp = strchr(bp, ',');
         bp = bp ? bp + 1 : NULL;
      }
      if (pn)
         c->bg535 = sgxws_usse_upload(c, false, pw, pn, NULL, 0);
      else
         c->bg535 = sgxws_usse_upload(c, false, w, 2, NULL, 0);
   } else {
      /* phas, the secondary programs' prologue up to its wdf, nop [end] */
      uint32_t w[12];

      w[0] = 0;
      w[1] = 0xfa440700;
      memcpy(w + 2, c->fixed.fs_uniform_sec.w + 2, 4 * 8);
      w[10] = 0x00000000;
      w[11] = 0xf8040140;
      c->sec_wait = sgxws_usse_upload(c, false, w, 6, NULL, 0);
   }
   /* every state-emit length up front: the code rings are never reset */
   for (int n = 1; n <= 32; n++)
      c->state_emit[n] = usse_load(c, &c->fixed.state_emit[n], true);

   /* VDM state programs that every frame ends with */
   c->empty_state = pds_secondary(&c->pds_vtx, 0, 0,
                                  doutu_w0(c, c->empty_v, true, 0), 0,
                                  &c->empty_state_rows);
   c->terminate = terminate_prog(c, 0x0016000e);

   /* pixel programs shared by every object without inputs, and the clear's */
   c->pds_empty_p = pds_secondary(&c->pds_pix, 0, 0,
                                  doutu_w0(c, c->empty_p, false, 0), 0, NULL);
   /* DOUTI: iterate the colour (source 0x20), 4 components, plain iteration,
    * last [D] */
   c->clear_pds =
      pds_pixel(c, doutu_w0(c, c->copy_fs, false, 0),
                doutu_w1_pixel(true, false), &clear_douti, NULL, NULL, NULL, 1,
                NULL, NULL);

   /* identity index buffer: glDrawArrays draws through it (STATE.md section 2) */
   p = ring_alloc(&c->gen, IDX_COUNT * 2, 4);
   for (int i = 0; i < IDX_COUNT; i += 2)
      p.p[i / 2] = (uint32_t)i | (uint32_t)(i + 1) << 16;
   c->idx = p.va;
   c->idx_count = IDX_COUNT;
   /* what a fetch of n dwords leaves out, at + 16 n: (0, 0, 1), (0, 1), (1),
    * each 16-byte aligned like every DMA source */
   p = ring_alloc(&c->gen, 64, DMA_ALIGN);
   memset(p.p, 0, 64);
   p.p[3] = p.p[6] = p.p[9] = p.p[12] = f32(1.0f);
   c->defaults = p.va;

   /* The clear's programs for every colour mask, made now: the persistent
    * part of the rings ends at the mark.  Made on demand they landed in the
    * frame part, which every frame reuses, so the next frame's masked clear
    * (an application that clears alpha at every swap) ran whatever
    * that frame had written there. */
   for (unsigned m = 0; m < 16; m++)
      clear_pds_masked(c, m);

   c->pds_pix.parts = c->pds_vtx.parts = c->gen.parts = c->vdm.parts = c->slots;
   ring_mark(&c->pds_pix);
   ring_mark(&c->pds_vtx);
   ring_mark(&c->gen);
   ring_mark(&c->vdm);
   return c;

fail:
   mesa_loge("sgx: context creation failed");
   ctx_free(c);
   return NULL;
}

void
sgxws_ctx_destroy(struct sgxws_ctx *c)
{
   sgxws_flush(c, 0);
   sgxws_wait_idle(c, 2000);
   ctx_free(c);
}

/* ------------------------------------------------------------------ render
 * target */

/* SGXAddRenderTarget's numbers (STATE.md sections 4 and 6; tools/state/build.py
 * rt_numbers) */
static void
rt_numbers(struct sgxws_rt_numbers *r, uint32_t w, uint32_t h, bool f535)
{
   uint32_t n, big, m;

   /* ISP regions: 16 wide on the 535, 32 on the 545 */
   r->xt = f535 ? (w + 15) >> 4 : (w + 31) >> 5;
   r->yt = (h + 15) >> 4;
   if (w * h < 0x4b000) {
      r->mode = 0;
      r->mx = (((r->xt + 1) >> 1) + 3) & ~3u;
      r->my = (((r->yt + 1) >> 1) + 3) & ~3u;
      r->mtile1 = r->mx << 22 | r->mx << 12 | r->mx;
      r->mtile2 = r->my << 22 | r->my << 12 | r->my;
      n = 2;
   } else {
      r->mode = 1;
      r->mx = (((r->xt + 3) >> 2) + 3) & ~3u;
      r->my = (((r->yt + 3) >> 2) + 3) & ~3u;
      r->mtile1 = 1u << 31 | r->mx << 22 | 2 * r->mx << 12 | 3 * r->mx;
      r->mtile2 = r->my << 22 | 2 * r->my << 12 | 3 * r->my;
      n = 4;
   }
   r->padx = r->mx * n;
   r->pady = r->my * n;
   r->te_screen = (r->yt - 1) << 12 | (r->xt - 1);
   r->mt_tiles = r->mx * r->my;
   r->region_bytes = r->padx * r->pady * 12;
   m = (r->padx > r->pady ? r->padx : r->pady) - 1;
   for (big = 1; m; m >>= 1)
      big <<= 1;
   r->tailptr_bytes = big * big * 4;
}

struct sgxws_rt *
sgxws_rt_create(struct sgxws_ctx *c, uint32_t w, uint32_t h)
{
   return sgxws_rt_create_samples(c, w, h, 1);
}

struct sgxws_rt *
sgxws_rt_create_samples(struct sgxws_ctx *c, uint32_t w, uint32_t h,
                        unsigned samples)
{
   struct sgxws_rt *s;

   if ((samples != 1 && samples != 4) || samples > c->dev->info.rt_max_samples)
      return NULL;
   if (!(s = calloc(1, sizeof(*s))))
      return NULL;
   s->w = w;
   s->h = h;
   s->samples = samples;
   rt_numbers(&s->n, w, h, c->dev->core->forms == SGX_FORMS_535);
   if (c->dev->kif->rt_init(c, s)) {
      free(s);
      return NULL;
   }
   return s;
}

enum sgxws_reset
sgxws_reset_status(struct sgxws_ctx *c)
{
   enum sgxws_reset r = c->reset;

   c->reset = SGXWS_RESET_NONE;
   return r;
}

void
sgxws_rt_destroy(struct sgxws_ctx *c, struct sgxws_rt *s)
{
   if (c->rt == s)
      sgxws_flush(c, 0);
   sgxws_wait_idle(c, 2000);
   c->dev->kif->rt_fini(c, s);
   free(s);
}

/* ------------------------------------------------------------------ per-frame
 * programs */

/* The end-of-tile program (STATE.md section 4): LIMM r0-r3 = the four PBE words,
 * EMITPIX them, EMITPIX the sideband word (STATE.md section 4).  It is the
 * target's, so it is made once per target and kept while its pool is in
 * use: code is never rewritten under a render that may run it. */
static uint32_t
eot_program(struct sgxws_ctx *c)
{
   const struct sgxws_rt *s = c->rt;
   const struct sgxws_target *t = &c->target;
   struct sgxws_ring *pool = &c->eot_pool[c->eot_cur];
   uint32_t pbe[4], side;
   struct sgxws_ptr p;

   for (unsigned i = 0; i < c->n_eot && !c->n_eot_override; i++) {
      const struct sgxws_eot *e = &c->eot[i];

      if (e->va == t->va && e->stride == t->stride && e->w == s->w &&
          e->h == s->h && e->pbe_format == t->pbe_format &&
          e->t1_layout == t->t1_layout && e->samples == MAX2(t->samples, 1) &&
          e->raw == t->raw) {
         pool->last_seq = sgxws_next_seq(c);
         return e->code;
      }
   }
   unsigned bytes = c->n_eot_override ? c->n_eot_override * 4 : 11 * 8;

   if (c->n_eot == SGXWS_EOT_CACHE || ring_room(pool) < bytes + USSE_ALIGN) {
      /* the other pool, emptied once the last render that ran code from it is
       * done */
      unsigned other = !c->eot_cur;

      pool = &c->eot_pool[other];
      if (sgxws_seq_after(pool->last_seq, c->done_seq) &&
          sgxws_wait_seq(c, pool->last_seq, 2000))
         mesa_loge(
            "sgx: a render with the end-of-tile pool's code did not finish");
      if (c->dev->kif->code_reset && c->dev->kif->code_reset(c->dev, &pool->bo))
         mesa_loge("sgx: end-of-tile pool reset failed");
      memset(pool->bo.map, 0, pool->size);
      pool->used = 0x100;
      pool->uploaded = 0;
      c->eot_cur = other;
      c->n_eot = 0;
   }

   if (c->n_eot_override) {
      /* a hardware test's, not cached: the next test brings its own */
      p = ring_alloc(pool, c->n_eot_override * 4, USSE_ALIGN);
      memcpy(p.p, c->eot_override, c->n_eot_override * 4);
      pool->last_seq = sgxws_next_seq(c);
      return p.va;
   }
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* SGX535 PBE (DDK sgxdefs.h, no UNIFIED_STORE_64BITS): emit 1 = clip
       * min/max (12-bit fields) + sideband TWOEMITS (0x10); emit 2 = stride,
       * COUNT 0x80 (b15), MEMLAYOUT 0 linear, PACKMODE 0 A8R8G8B8, address +
       * sideband TILERELATIVE | DITHER (0xc). Apple's EOT behind 4 nops: the
       * EOT task's first instructions are lost (REG-AUDIT.md, 2026-12-11) */
      const uint32_t sb1 = 0x10,
                     sb2 = (0x4 | 0x8) | (t->t1_layout == 0
                                ? (uint32_t)SGX_OPT_NUM("SGX535_SB2_OR", 0) : 0);
      uint32_t *q;

      p = ring_alloc(pool, 11 * 8, USSE_ALIGN);
      q = p.p;
      pbe[0] = 0;
      pbe[1] = (s->h - 1) << 12 | (s->w - 1); /* YMAX b12, XMAX b0 (sgxgen) */
      pbe[2] = ((t->stride - 1) >> 1) << 16 | 0x8000;
      /* PACKMODE b28-31: 0 = A8R8G8B8 (BGRA bytes); an RGBA8 target (the
       * 545's pbe_format 1) needs PACKMODE 1 (A8B8G8R8): SGX535_PACK_RGBA overrides */
      /* MEMLAYOUT b26-27: 0 linear; a twiddled target (t1_layout 0):
       * SGX535_PBE_TWIDDLE (bring-up, value unknown) */
      if (t->t1_layout == 0)
         pbe[2] |= ((uint32_t)SGX_OPT_NUM("SGX535_PBE_TWIDDLE", 2) & 3) << 26;
      if (t->pbe_format == 1)
         pbe[2] |= (uint32_t)SGX_OPT_NUM("SGX535_PACK_RGBA", 1) << 28; /* 1 = A8B8G8R8 [HW sweep 2026-12-11] */
      pbe[3] = t->va & ~3u;
      for (unsigned k = 0; k < 4; k++, q += 2)
         q[0] = 0, q[1] = 0xf8000140; /* nop */
      for (uint32_t r = 0; r < 4; r++, q += 2)
         usse_limm(q, pbe[r], r);
      q[0] = (sb1 & 0x3f) << 22 | 0x00200080; /* emit.t0 r0, r1 + sideband 1 */
      q[1] = 0xfb200000 | (sb1 & 0x3000) << 10 | ((sb1 >> 3) & 0x1f8);
      q[2] = (sb2 & 0x3f) << 22 | 0x00208180; /* emit r2, r3 + sideband 2, end */
      q[3] = 0xfb240000 | (sb2 & 0x3000) << 10 | ((sb2 >> 3) & 0x1f8);
      q[4] = 0, q[5] = 0xf8000140;
      (void)side;
   } else {
   p = ring_alloc(pool, 7 * 8, USSE_ALIGN);
   sgx_pack(&pbe[0], PBE_STATE_WORD0, w0)
   { /* clip min [D] */
      w0.x_min = 0;
      w0.y_min = 0;
   }
   sgx_pack(&pbe[1], PBE_STATE_WORD1, w1)
   { /* clip max [C] */
      w1.x_max = s->w - 1;
      w1.y_max = s->h - 1;
   }
   sgx_pack(&pbe[2], PBE_STATE_WORD2, w2) /* b15 [D] */
   {
      w2.pitch = (t->stride - 1) >> 1; /* [C] */
      /* 4x: the 2x2 samples resolved into the pixel (STATE.md
       * "Multisampling (4x)", ms4: 016f8000 -> 416f8000) */
      w2.downscale = t->samples > 1 ? 1 : 0;
   }
   sgx_pack(&pbe[3], PBE_STATE_WORD3, w3) /* [D] */
      w3.address = SGX_DEV_ADDR(t->va);
   sgx_pack(&side, PBE_SIDEBAND, sb)
   {
      sb.format = t->pbe_format;
      sb.dither = !t->raw;
      sb.twiddled = t->t1_layout == SGX_TEXSTATE_LAYOUT_TWIDDLED;
   }
   p.p[0] = 0; /* phas.i #0, #0 [wait=7] */
   p.p[1] = 0xfa440700;
   for (uint32_t r = 0; r < 4; r++)
      usse_limm(p.p + 2 + 2 * r, pbe[r], r);
   p.p[10] = 0x00200080; /* emit the four PBE words */
   p.p[11] = 0xfb200100;
   p.p[12] = (side & 0x3f) << 22 | 0x00208180; /* emit the sideband word, end */
   p.p[13] = 0xfb240000 | (side & 0x3000) << 10 | ((side >> 3) & 0x1f8);
   }
   c->eot[c->n_eot++] = (struct sgxws_eot){
      .va = t->va,
      .stride = t->stride,
      .w = s->w,
      .h = s->h,
      .pbe_format = t->pbe_format,
      .t1_layout = t->t1_layout,
      .samples = MAX2(t->samples, 1),
      .raw = t->raw,
      .code = p.va,
   };
   pool->last_seq = sgxws_next_seq(c);
   return p.va;
}

void
sgxws_hwt_eot(struct sgxws_ctx *c, const uint32_t *words, unsigned n)
{
   c->n_eot_override = words ? MIN2(n, SGXWS_EOT_OVERRIDE_WORDS) : 0;
   if (words)
      memcpy(c->eot_override, words, c->n_eot_override * 4);
}

/* The pixel event program, written for the event word the 3D passes it
 * (STATE.md "The pixel event program"): in1 holds the event flags, in0 the
 * tile position, in2 the word DOUTA forwards.
 *   in1 & 8      -> start the ptoff task, done;
 *   in1 & 2      -> without in1 & 0x100: DOUTA in2 to attribute 0, then the
 *                   end-of-tile task, its w1 carrying the tile position
 *                   (in0 << 3 within 0x3ffff8), b23, and b22 from in1 & 4;
 *                   with it: the emit task;
 *   in1 & 4      -> the emit task;
 *   otherwise    -> done. */
static uint32_t
pixel_event(struct sgxws_ctx *c, uint32_t eot, uint32_t *rows)
{
   const struct sgx_pds_reg t1 = DS1(0x30), t0 = DS0(0x30);
   struct pds p = {0};

   if (c->dev->core->forms == SGX_FORMS_535) {
      /* Apple's 535 pixel event program (GL __TEXT 0x3522f460): tile position
       * and end of render go in DOUTU word 2 (TILEX b11-18, TILEY b19-26, EOR
       * b27, PBENABLE b28).
       *   in1 & ds1[4] (8): DOUTU ptoff (ds0[0], ds0[1], ds1[0])
       *   in1 & ds1[5] (2): w2 = (in0<<11 & ds0[4]) | ds0[5] | (in0<<11 &
       *     ds0[6]) | (in1<<25 & ds0[7]); DOUTU end of tile (ds1[2], ds1[3], w2)
       *   in1 & ds1[6] (4): DOUTU emit (ds0[2], ds0[3], ds1[1])
       * Its DOUTUs have no PDSDMADEPENDENCY (b21): the program issues no DMA,
       * so a task waiting for one never starts. Words written out here, not
       * through pds_fix535. */
      static const uint32_t code535[] = {
         0xcf821070, 0x8700c100, 0x90000005, 0x07000305, 0xaf000000,
         0xcf821470, 0x8700c100, 0x90000013, 0xf7800b70, 0xcf08c070,
         0xc70ac030, 0xf7800b70, 0xcf0cc070, 0xc760c030, 0xf7811970,
         0xcf0ec070, 0xc760c030, 0x07603605, 0xaf000000, 0xcf821870,
         0x8700c100, 0x90000017, 0x07040385, 0xaf000000,
      };
      const uint32_t nodep = ~(DOUTU535_MARK | 0x1ffu << 22 | 1u << 21);

      pds_d0(&p, 0, doutu_w0(c, c->pe_ptoff, false, 0) & nodep);
      pds_d0(&p, 1, 0);
      pds_d0(&p, 2, doutu_w0(c, c->pe_emit, false, 4) & nodep);
      pds_d0(&p, 3, 4u << 27);
      pds_d0(&p, 4, 0x0007f800);
      pds_d0(&p, 5, 0x10000000); /* EOT w2 base: PBENABLE */
      pds_d0(&p, 6, 0x07f80000);
      pds_d0(&p, 7, 0x08000000);
      pds_d1(&p, 0, 0);          /* ptoff w2 */
      pds_d1(&p, 1, 0x18000000); /* emit w2: END_OF_RENDER | PBENABLE */
      pds_d1(&p, 2, doutu_w0(c, eot, false, 4) & nodep);
      pds_d1(&p, 3, 4u << 27);
      pds_d1(&p, 4, 8);
      pds_d1(&p, 5, 2);
      pds_d1(&p, 6, 4);
      pds_d1(&p, 7, 0);
      for (unsigned i = 0; i < ARRAY_SIZE(code535); i++)
         CODE(&p, code535[i]);
      return pds_emit(&c->pds_pix, &p, rows);
   }

   /* DS0: the two task DOUTUs as pairs, the end-of-tile w1's masks */
   pds_d0(&p, 0, doutu_w0(c, c->pe_ptoff, false, 0));
   pds_d0(&p, 1, 0);
   pds_d0(&p, 2, doutu_w0(c, c->pe_emit, false, 4));
   pds_d0(&p, 3,
          sgx_pds_doutu_w1(&(struct sgx_pds_doutu){.b22 = true, .b23 = true}));
   pds_d0(&p, 4, 0x3ffff8); /* the tile position field */
   pds_d0(&p, 5, sgx_pds_doutu_w1(&(struct sgx_pds_doutu){.b22 = true}));
   /* DS1: the end-of-tile w0, DOUTA's control, the in1 tests, b23 */
   pds_d1(&p, 0, doutu_w0(c, eot, false, 4));
   pds_d1(&p, 1, 0);
   pds_d1(&p, 2, 8);
   pds_d1(&p, 3, 2);
   pds_d1(&p, 4, 4);
   pds_d1(&p, 5, 0x100);
   pds_d1(&p, 6, sgx_pds_doutu_w1(&(struct sgx_pds_doutu){.b23 = true}));

   enum { EOT_TEST = 5, EMIT = 11, EOT = 13, EMIT_TEST = 22, DONE = 27 };
   /*  0 */ CODE(&p, pds_alu(SGX_PDS_OPC_AND, IN(1), DS1(2), t1));
   /*  1 */ CODE(&p, pds_tst(t1));
   /*  2 */ CODE(&p, pds_bra_p0(EOT_TEST));
   /*  3 */ pds_doutu(&p, MV, 0, 0, 0, 1, 0, 0); /* ptoff */
   /*  4 */ CODE(&p, pds_halt());
   /*  5 */ CODE(&p, pds_alu(SGX_PDS_OPC_AND, IN(1), DS1(3), t1));
   /*  6 */ CODE(&p, pds_tst(t1));
   /*  7 */ CODE(&p, pds_bra_p0(EMIT_TEST));
   /*  8 */ CODE(&p, pds_alu(SGX_PDS_OPC_AND, IN(1), DS1(5), t1));
   /*  9 */ CODE(&p, pds_tst(t1));
   /* 10 */ CODE(&p, pds_bra_p0(EOT));
   /* 11 */ pds_doutu(&p, MV, 1, 0, 0, 1, 0, 0); /* emit */
   /* 12 */ CODE(&p, pds_halt());
   /* 13 */ CODE(&p, pds_movs(MV, 0x21, 0, 0, 3, 0, 0, DOUTA)); /* in2, ds1[1] */
   /* 14 */ CODE(&p, pds_shl(IN(0), 3, t1));
   /* 15 */ CODE(&p, pds_alu(SGX_PDS_OPC_AND, DS0(4), t1, t0));
   /* 16 */ CODE(&p, pds_alu(SGX_PDS_OPC_OR, t0, DS1(6), t0));
   /* 17 */ CODE(&p, pds_shl(IN(1), 20, t1));
   /* 18 */ CODE(&p, pds_alu(SGX_PDS_OPC_AND, DS0(5), t1, t1));
   /* 19 */ CODE(&p, pds_alu(SGX_PDS_OPC_OR, t0, t1, t0));
   /* 20 */ pds_doutu(&p, MV, 0x18, 0, 2, 0, 0, 0); /* ds1[0], t0 */
   /* 21 */ CODE(&p, pds_halt());
   /* 22 */ CODE(&p, pds_alu(SGX_PDS_OPC_AND, IN(1), DS1(4), t1));
   /* 23 */ CODE(&p, pds_tst(t1));
   /* 24 */ CODE(&p, pds_bra_p0(DONE));
   /* 25 */ pds_doutu(&p, MV, 1, 0, 0, 1, 0, 0); /* emit */
   /* 26 */ CODE(&p, pds_halt());
   /* 27 */ CODE(&p, pds_halt());
   assert(p.nc == 28);
   return pds_emit(&c->pds_pix, &p, rows);
}

/* The background object: every tile starts by loading the target's old
 * contents (a sample of the surface as a strided texture) [D]. */
static void
background(struct sgxws_ctx *c)
{
   const struct sgxws_rt *s = c->rt;
   struct pds p = {0};
   uint32_t rows, va, tex[4];

   if (c->dev->core->forms == SGX_FORMS_535 && c->target.va &&
       !SGX_ENV("SGX535_BG") && !SGX_ENV("SGX535_BGPROG")) {
      /* Apple's background (iOS captures, every scene): the old contents as
       * a texture, sampled once per pixel -- ds0 {DOUTU w0 | b20 (samples),
       * w1, DOUTI 0x0000f800, 0, ctrl 0x001e0090 (clamp, clamp), format/size
       * (RGBA8 0x0d, NPOT b31 | w-1 << 12 | h-1), 0, 0}, ds1 {w2 0x20, 0,
       * address, 0}, code 07000305 07040002 07082304 af000000; the pixel
       * program mov o0, pa0 [end] */
      pds_d0(&p, 0, (doutu_w0(c, c->copy_fs, false, 0) & ~(1u << 21)) |
                       1u << 20);
      pds_d0(&p, 1, 0);
      pds_d0(&p, 2, 0x0000f800);
      pds_d0(&p, 3, 0);
      /* bring-up overrides: SGX535_BGT0 (word 0), SGX535_BGTYPE (b29-31),
       * SGX535_BGFMT (b24-28) */
      /* the 545's texture words (csbgen tex.xml) hold on the 535: layout
       * STRIDED (6) with the pitch in word 0, format BGRA8888 (0x0c; Apple's
       * 0x0d RGBA swaps R and B for our A8R8G8B8 target); Apple's NPOT 4 is
       * its tiled render targets [HW 2026-12-11: LINEAR (3) sheared every
       * width that isn't a multiple of 32] */
      uint32_t t0, pitch = MAX2(c->target.stride, s->w);

      sgx_pack(&t0, TEXSTATE_STRIDED_WORD0, w0)
      {
         w0.wrap_s = w0.wrap_t = SGX_TEXSTATE_WRAP_CLAMP;
         w0.pitch_lo = (pitch - 1) & 7;
         w0.pitch_hi = (pitch - 1) >> 3;
      }
      if (pitch == align(s->w, 32)) {
         sgx_pack(&t0, TEXSTATE_WORD0, w0)
         {
            w0.wrap_s = w0.wrap_t = SGX_TEXSTATE_WRAP_CLAMP;
            w0.no_mipmaps = true;
         }
      }
      t0 = SGX_OPT_NUM("SGX535_BGT0", t0);
      pds_d0(&p, 4, t0);
      sgx_pack(&p.ds0[5], TEXSTATE_WORD1, w1)
      {
         /* LINEAR when the rows are align(w, 32) apart, the 535 LINEAR pitch (STRIDED then reads wrong
          * rows: 128, 256, 640 wide), STRIDED otherwise [HW] */
         w1.layout = c->target.t1_layout == 0 ? SGX_TEXSTATE_LAYOUT_TWIDDLED
                     : pitch == align(s->w, 32) ? SGX_TEXSTATE_LAYOUT_LINEAR
                                                : SGX_TEXSTATE_LAYOUT_STRIDED;
         /* the target's own sampling format: an RGBA8 target is stored
          * A8B8G8R8 since PACKMODE 1 (0x0d), a BGRA one 0x0c */
         w1.format = c->target.pbe_format == 1 ? c->target.t1_format
                                               : SGX_TEXSTATE_FORMAT_BGRA8888;
         w1.width = s->w - 1;
         w1.height = s->h - 1;
      }
      p.n0 = MAX2(p.n0, 6);
      pds_d0(&p, 6, 0);
      pds_d0(&p, 7, 0);
      pds_d1(&p, 0, 0x20);
      pds_d1(&p, 1, 0);
      pds_d1(&p, 2, (uint32_t)c->target.va);
      pds_d1(&p, 3, 0);
      CODE(&p, 0x07000305);
      CODE(&p, 0x07040002);
      CODE(&p, 0x07082304);
      CODE(&p, pds_halt());
      p.du[0][0] = 0, p.du[0][1] = 1, p.du[0][2] = 0x40, p.ndu = 1;
      va = pds_emit(&c->pds_pix, &p, &rows);
      c->bg_pds[0] = pds_word(c, c->pds_empty_p, 1);
      c->bg_pds[1] = 0x1e038001;
      c->bg_pds[2] = pds_word(c, va, rows);
      return;
   }
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* a lone DOUTU: no PDSDMADEPENDENCY (Apple sets b21 only with a DMA);
       * size word USETASKSIZE 3 | USE_SEC_EXEC, PIXELSIZE 0 (limm o0 reads no
       * input; PIXELSIZE 1 with no input stalls) */
      va = pds_pixel(c, doutu_w0(c, c->bg535, false, 0) & ~(1u << 21), 0, NULL,
                     NULL, NULL, NULL, 0, NULL, &rows);
      c->bg_pds[0] = pds_word(c, c->pds_empty_p, 1);
      c->bg_pds[1] = 0x00038000;
      c->bg_pds[2] = pds_word(c, va, rows);
      return;
   }

   pds_d0(&p, 0, doutu_w0(c, c->copy_fs, false, 0));
   pds_d0(&p, 1, doutu_w1_pixel(false, true));
   pds_d1(&p, 0, 0);
   /* DOUTI: sample texture coordinate set 0, a pure sample (source 0x24), the
    * last */
   pds_d1(&p, 1,
          sgx_pds_douti_w0(&(struct sgx_pds_douti){.sample_set = 1,
                                                   .src = 0x24,
                                                   .last_sample = true}));
   pds_d0(&p, 2, 0);
   pds_d0(&p, 3, 0);
   /* DOUTT: T0 clamps S and T and, strided, holds the pitch (TEX.md), else
    * nearest, no mipmaps; T1 = the target's layout, format and size; T2 =
    * address; T3 [G] */
   if (c->target.t1_layout == SGX_TEXSTATE_LAYOUT_STRIDED) {
      sgx_pack(&tex[0], TEXSTATE_STRIDED_WORD0, t0)
      {
         t0.wrap_s = t0.wrap_t = SGX_TEXSTATE_WRAP_CLAMP;
         t0.pitch_lo = (c->target.stride - 1) & 7;
         t0.pitch_hi = (c->target.stride - 1) >> 3;
      }
   } else {
      sgx_pack(&tex[0], TEXSTATE_WORD0, t0)
      {
         t0.wrap_s = t0.wrap_t = SGX_TEXSTATE_WRAP_CLAMP;
         t0.no_mipmaps = true;
      }
   }
   sgx_pack(&tex[1], TEXSTATE_WORD1, t1)
   {
      t1.layout = c->target.t1_layout;
      t1.format = c->target.t1_format;
      t1.width = s->w - 1;
      t1.height = s->h - 1;
   }
   sgx_pack(&tex[2], TEXSTATE_WORD2, t2) t2.address =
      SGX_DEV_ADDR(c->target.va);
   sgx_pack(&tex[3], TEXSTATE_WORD3, t3)
   {
   }
   pds_d1(&p, 2, tex[0]);
   pds_d1(&p, 3, tex[1]);
   pds_d0(&p, 4, tex[2]);
   pds_d0(&p, 5, tex[3]);
   pds_doutu(&p, MV, 0, 0, 0, 1, 2, 3);
   CODE(&p, pds_movs(MV, 1, 0, 3, 0, 1, 1, DOUTI));
   CODE(&p, pds_movs(MV, 2, 1, 2, 3, 0, 1, DOUTT));
   CODE(&p, pds_halt());
   va = pds_emit(&c->pds_pix, &p, &rows);
   c->bg_pds[0] = pds_word(c, c->pds_empty_p, 1);
   c->bg_pds[1] = pds_sizeinfo(1, 0, 0);
   c->bg_pds[2] = pds_word(c, va, rows);
}

/* ------------------------------------------------------------------ recording */

bool
sgxws_recording(struct sgxws_ctx *c)
{
   return c->rt != NULL;
}

const struct sgxws_bo *
sgxws_target_bo(const struct sgxws_ctx *c)
{
   return c->rt ? c->target.bo : NULL;
}

int
sgxws_begin(struct sgxws_ctx *c, struct sgxws_rt *rt,
            const struct sgxws_target *t)
{
   /* the same memory: the frame goes on.  The caller's buffer is the one
    * the frame now renders for (sgxws_target_bo): another resource of the
    * same memory may have begun it, and a readback of this one must find
    * its render here and end it (fixed-clip-enables under
    * ARB_framebuffer_object read the frame before, with this left stale) */
   if (c->rt == rt && c->target.va == t->va) {
      c->target.bo = t->bo;
      return 0;
   }
   if (c->rt) {
      int e = sgxws_flush(c, 0);

      if (e)
         return e;
   }
   c->rt = rt;
   c->target = *t;
   c->vdm_start = c->vdm.bo.va + c->vdm.used;
   c->draws = 0;
   c->ta_kicks = c->seg_draws = 0;
   c->last_blk_n = c->last_u_va = 0;
   c->last_vsec_va = 0;
   c->n_stc = c->stc_next = 0;
   c->n_fsc = c->fsc_next = 0;
   c->n_ubo_copy = c->ubo_copy_next = 0;
   c->n_use = 0;
   c->bias_set = false;
   c->bias_units = 0;
   c->bias_factor = 0.0f;
   c->clip = (struct sgxws_rect){0, 0, rt->w, rt->h};
   c->damage = (struct sgxws_rect){0, 0, 0, 0};

   /* the render details are the target's: written at the kick, once its
    * previous render is done */
   c->pixev = pixel_event(c, eot_program(c), &c->pixev_rows);
   background(c);
   return 0;
}

static uint32_t *
vdm_slot(struct sgxws_ctx *c)
{
   return ring_alloc(&c->vdm, 4, 4).p;
}

/* a state program in the VDM stream (STATE.md section 2): the program, then
 * its data rows and what it DMAs */
static void
vdm_state(struct sgxws_ctx *c, enum SGX_VDMCTRL_BLOCK_TYPE type, uint32_t va,
          uint32_t rows, enum SGX_VDMCTRL_STATE_KIND kind, uint32_t dwords,
          uint32_t buffer_index)
{
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* Apple's 535 stream (iOS captures cap-tri, r_00192000): a TA block's
       * info is rows | 0x2000 + buffer | 0x20200 | SD b15 | size; a DMA
       * update goes once per pipe (0x12100, 0x14100); the TA terminate is
       * rows | MTE_EMIT | SD | pipe 1 | 1 partition | 1 chunk (0x2a201) */
      uint32_t size = (dwords + 3) >> 2, w0 = (uint32_t)type << 29 | va >> 4;
      uint32_t *p;

      if (type == SGX_VDMCTRL_BLOCK_TYPE_PDS_STATE_TERMINATE) {
         p = vdm_slot(c), *p = w0;
         p = vdm_slot(c), *p = rows << 26 | 0x0002a201;
      } else if (kind == SGX_VDMCTRL_STATE_KIND_TA_BLOCK) {
         p = vdm_slot(c), *p = w0;
         p = vdm_slot(c);
         *p = rows << 26 | (0x2000 + buffer_index) | 0x20200 | 1u << 15 | size;
      } else {
         /* bring-up: SGX535_VDMSZ=<value> replaces the size, SGX535_VDMSZSH
          * shifts it */
         uint32_t sz = SGX_OPT_NUM("SGX535_VDMSZ", size)
                       << SGX_OPT_NUM("SGX535_VDMSZSH", 0);
         for (unsigned pipe = 0; pipe < 2; pipe++) {
            p = vdm_slot(c), *p = w0;
            p = vdm_slot(c), *p = rows << 26 | (pipe ? 0x14100 : 0x12100) | sz;
         }
      }
      return;
   }
   sgx_pack(vdm_slot(c), VDMCTRL_PDS_STATE0, s0)
   {
      s0.block_type = type;
      s0.pds_addr = SGX_DEV_ADDR(va);
   }
   sgx_pack(vdm_slot(c), VDMCTRL_PDS_STATE1, s1)
   {
      s1.data_rows = rows;
      s1.kind = kind;
      s1.attr_size = (dwords + 3) >> 2;
      s1.buffer_index = buffer_index;
   }
}

/* A TA state block goes to the MTE through a VDM state program: DMA the block
 * into USSE attributes, run a task that emits them (STATE.md section 2) */
static void
state_block(struct sgxws_ctx *c, const uint32_t *blk, uint32_t n,
            uint32_t dma_dwords, uint32_t kind)
{
   struct sgxws_ptr b;
   struct pds p = {0};
   uint32_t rows, va;
   /* perf 2026-12-14 (SGX_PERF_STCACHE, default on): a block this frame's
    * slot already holds, with the program that DMAs it: both again (the
    * ring part is the frame's until it is submitted; the VDM state update
    * that names the program is still emitted, with its own buffer index) */
   bool stc = n <= ARRAY_SIZE(c->stc[0].blk) && !c->dev->state_always &&
              SGX_PERF_SWITCH("SGX_PERF_STCACHE", true);

   if (stc) {
      for (unsigned i = 0; i < c->n_stc; i++) {
         if (c->stc[i].n == n && c->stc[i].dma == dma_dwords &&
             c->stc[i].kind == kind && !memcmp(c->stc[i].blk, blk, n * 4)) {
            va = c->stc[i].va;
            rows = c->stc[i].rows;
            c->perf_stc_hits++;
            if (SGX_ENV("SGX535_TRACE")) {
               fprintf(stderr, "blk (again: pds @%08x) n %u dma %u kind %u:", va, n,
                       dma_dwords, kind);
               for (uint32_t k = 0; k < n; k++)
                  fprintf(stderr, " %08x", blk[k]);
               fputc('\n', stderr);
            }
            goto emit;
         }
      }
   }
   b = ring_alloc(&c->pds_vtx, dma_dwords * 4, DMA_ALIGN);
   /* (the frame rings' headroom covers an object and its clip objects) */
   memset(b.p, 0, dma_dwords * 4);
   memcpy(b.p, blk, n * 4);
   if (SGX_ENV("SGX535_TRACE")) {
      fprintf(stderr, "blk @%08x n %u dma %u kind %u:", b.va, n, dma_dwords, kind);
      for (uint32_t i = 0; i < n; i++)
         fprintf(stderr, " %08x", blk[i]);
      fputc('\n', stderr);
   }
   /* the VDM state program (PDS.md): tst; bra; doutd; tst; bra; doutd; doutu */
   pds_d0(&p, 0, b.va);
   pds_d0(&p, 1, dma_ctrl(c, dma_dwords, 0, kind, 1));
   pds_d0(&p, 2, 0);
   pds_d0(&p, 3, 0);
   pds_d0(&p, 4, doutu_w0(c, c->state_emit[n], true, 0));
   pds_d0(&p, 5, 0);
   CODE(&p, pds_tst(DS0(0)));
   CODE(&p, pds_bra_p0(6));
   CODE(&p, pds_movs(MV, 0, 0, 0, 1, 0, 0, DOUTD));
   CODE(&p, pds_tst(DS0(2)));
   CODE(&p, pds_bra_p0(6));
   CODE(&p, pds_movs(MV, 1, 0, 0, 1, 0, 0, DOUTD));
   pds_doutu(&p, MV, 2, 0, 0, 1, 2, 0);
   CODE(&p, pds_halt());
   va = pds_emit(&c->pds_vtx, &p, &rows);
   if (stc) {
      unsigned i = c->n_stc < ARRAY_SIZE(c->stc) ? c->n_stc++
                                                  : c->stc_next++ % ARRAY_SIZE(c->stc);

      memcpy(c->stc[i].blk, blk, n * 4);
      c->stc[i].n = n;
      c->stc[i].dma = dma_dwords;
      c->stc[i].kind = kind;
      c->stc[i].va = va;
      c->stc[i].rows = rows;
   }
emit:
   vdm_state(c, SGX_VDMCTRL_BLOCK_TYPE_PDS_STATE, va, rows,
             SGX_VDMCTRL_STATE_KIND_TA_BLOCK, n, c->vdm_counter);
   c->vdm_counter = (c->vdm_counter + 1) & 3;
   c->last_blk_n = n <= ARRAY_SIZE(c->last_blk) ? n : 0;
   if (c->last_blk_n)
      memcpy(c->last_blk, blk, n * 4);
}

/* Vertices per USSE task: 128 / output dwords, at most 16 [D: 4 and 8
 * output dwords 16 vertices, 12 10, 16 8, 20 6, 24 5; the input dwords don't
 * count, 16 in still gives 16].  Half that (64 / output dwords) hung the GPU
 * at 12 output dwords. */
static uint32_t
vertices_per_task(const struct sgx_core *core, uint32_t out_dwords)
{
   uint32_t o = (out_dwords + 3) & ~3u,
            v = core->vertex_task_dwords / (o ? o : 4);

   return v > core->vertex_task_max ? core->vertex_task_max : v;
}

/* A draw: index list + vertex fetch program (STATE.md section 2; PDS.md,
 * program forms): per stride a MUL16 of the index into ds1[0x32],
 * then each DMA adds it to its address; the defaults DMA plainly. */
static void
vdm_fetch(struct sgxws_ctx *c, uint32_t prim, uint32_t count, uint32_t idx,
          const struct sgxws_fetch *f, unsigned nf, uint32_t vs,
          uint32_t in_dwords, uint32_t out_dwords, uint32_t temps, uint32_t vpt)
{
   struct pds p = {0};
   uint32_t rows, va, batch = 16, row = 0, nstride = 0, last = ~0u;

   for (unsigned i = 0; i < nf; i++, row++) {
      if (f[i].stride != last) {
         pds_d1(&p, 2 * nstride, f[i].stride);
         pds_d1(&p, 2 * nstride + 1, 0);
         CODE(&p, pds_alu(SGX_PDS_OPC_MUL16, IN(0), DS1(2 * nstride),
                          DS1(0x32))); /* index * stride */
         nstride++;
         last = f[i].stride;
      }
      pds_d0(&p, 2 * row, f[i].va);
      pds_d0(&p, 2 * row + 1, dma_ctrl(c, f[i].dwords, f[i].reg, 0, 0));
      CODE(&p, pds_movs(MV_X, row, 0x19, 0, 1, 2, 2, DOUTD)); /* + ds1[0x32] */
      if (f[i].defaults && f[i].dwords < 4) {
         row++;
         pds_d0(&p, 2 * row, c->defaults + f[i].dwords * 16);
         pds_d0(&p, 2 * row + 1,
                dma_ctrl(c, 4 - f[i].dwords, f[i].reg + f[i].dwords, 0, 0));
         CODE(&p, pds_movs(MV, row, 0, 0, 1, 2, 2, DOUTD));
      }
   }
   pds_d0(&p, 2 * row, doutu_w0(c, vs, true, temps));
   pds_d0(&p, 2 * row + 1, 0);
   pds_doutu(&p, MV_CC3, row, 0, 0, 1, 3, 3);
   CODE(&p, pds_halt());
   va = pds_emit(&c->pds_vtx, &p, &rows);
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* Apple's 535 draw (iOS capture cap-tri): word 0 b24, batch 16; word
       * 5: out size b25, min(n, 3) b23, in size b8, rows b0 */
      uint32_t w[6] = {
         (uint32_t)SGX_VDMCTRL_BLOCK_TYPE_INDEX_LIST << 29 | prim << 26 |
            0x00c00000 | 0x01000000 | count,
         idx & ~1u,
         (batch - 1) << 28,
         0x003fffff,
         (vpt - 1) << 28 | va >> 4,
         (out_dwords + 3) >> 2 << 25 | (MIN2(vpt - 1, 3)) << 23 |
            ((in_dwords * 4 + 0xf) >> 4) << 8 | rows,
      };

      for (unsigned i = 0; i < 6; i++)
         *vdm_slot(c) = w[i];
      return;
   }
   sgx_pack(vdm_slot(c), VDMCTRL_INDEX_LIST0, w0)
   {
      w0.prim = prim;
      w0.index_count = count;
   }
   sgx_pack(vdm_slot(c), VDMCTRL_INDEX_LIST1, w1) w1.index_addr =
      SGX_DEV_ADDR(idx); /* 16-bit indices */
   sgx_pack(vdm_slot(c), VDMCTRL_INDEX_LIST2, w2) w2.batch = batch - 1;
   sgx_pack(vdm_slot(c), VDMCTRL_INDEX_LIST3, w3)
   {
   }
   sgx_pack(vdm_slot(c), VDMCTRL_INDEX_LIST4, w4)
   {
      w4.vertices_per_task = vpt - 1;
      w4.pds_addr = SGX_DEV_ADDR(va);
   }
   sgx_pack(vdm_slot(c), VDMCTRL_INDEX_LIST5, w5)
   {
      w5.out_size = (out_dwords + 3) >> 2;
      w5.n_min3 = vpt - 1 < 3 ? vpt - 1 : 3;
      w5.in_size = (in_dwords * 4 + 0xf) >> 4;
      w5.data_rows = rows;
   }
}

/* the vertices packed, attr_dwords apart at vb: DMAs of at most 16 dwords,
 * as the secondary DMAs (a longer one lost what came after: a lit vertex of
 * 5 attributes, 20 dwords, got garbage in its last one) */
static void
vdm_draw(struct sgxws_ctx *c, uint32_t prim, uint32_t count, uint32_t idx,
         uint32_t vb, uint32_t stride, uint32_t attr_dwords, uint32_t vs,
         uint32_t in_dwords, uint32_t out_dwords, uint32_t temps, uint32_t vpt)
{
   struct sgxws_fetch f[8];
   unsigned nf = 0;

   for (uint32_t off = 0; off < attr_dwords && nf < 8; off += 16)
      f[nf++] = (struct sgxws_fetch){
         .va = vb + off * 4,
         .stride = stride,
         .dwords = attr_dwords - off < 16 ? attr_dwords - off : 16,
         .reg = off};
   vdm_fetch(c, prim, count, idx, f, nf, vs, in_dwords, out_dwords, temps, vpt);
}

/* headroom one object needs in the frame rings, beyond its vertices */
#define OBJ_PDS 0x800
#define OBJ_VDM 0x200

static bool
frame_has_room(struct sgxws_ctx *c, uint32_t vertex_bytes)
{
   return ring_room(&c->gen) > vertex_bytes + 0x200 &&
          ring_room(&c->pds_pix) > OBJ_PDS &&
          ring_room(&c->pds_vtx) > OBJ_PDS &&
          ring_room(&c->vdm) > OBJ_VDM + 0x40;
}

/* make room for one more object, submitting the frame so far if need be (the
 * next render starts from its pixels, as every render does, and its depth) */
static int
make_room(struct sgxws_ctx *c, uint32_t vertex_bytes)
{
   struct sgxws_rt *rt = c->rt;
   struct sgxws_target t = c->target;
   int e;

   if (frame_has_room(c, vertex_bytes))
      return 0;
   c->room_flushes++;
   if ((e = sgxws_flush(c, 0)))
      return e;
   t.zls_load = t.zls_va != 0; /* and its depth and stencil */
   if ((e = sgxws_begin(c, rt, &t)))
      return e;
   return frame_has_room(c, vertex_bytes) ? 0 : -E2BIG;
}

/* A depth-biased draw: the frame takes its units and factor, or, when it
 * has others, is submitted and the draw starts the next */
static int
depth_bias(struct sgxws_ctx *c, const struct sgxws_state *st)
{
   struct sgxws_rt *rt = c->rt;
   struct sgxws_target t = c->target;
   int e;

   if (!st->depth_bias)
      return 0;
   if (c->bias_set &&
       (c->bias_units != st->bias_units || c->bias_factor != st->bias_factor)) {
      if ((e = sgxws_flush(c, 0)))
         return e;
      t.zls_load = t.zls_va != 0;
      if ((e = sgxws_begin(c, rt, &t)))
         return e;
   }
   c->bias_set = true;
   c->bias_units = st->bias_units;
   c->bias_factor = st->bias_factor;
   return 0;
}

/* TA state region clip, in tiles, inclusive */
static void
region_clip(uint32_t *w, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
   sgx_pack(&w[0], TA_STATE_REGION_CLIP0, r0)
   {
      r0.x_min = x0;
      r0.x_max = x1;
   }
   sgx_pack(&w[1], TA_STATE_REGION_CLIP1, r1)
   {
      r1.y_min = y0;
      r1.y_max = y1;
   }
}

/* A pass-type-3 object: writes the visible bits under it and draws nothing
 * (ISPC b25-27: 1 sets, 0 resets), with its region clip */
static uint32_t clear535_code(struct sgxws_ctx *c, uint32_t argb);
static void rclip535(uint32_t *w, const struct sgxws_rt *r);

/* SGX535 viewport-generate object: the 535 draw block (clear535's) with pass
 * type 3, no colour, ISPC func = set/reset, vertices in clip space through
 * clear_vs (xyzw + a colour dword) */
static void
vpgen535(struct sgxws_ctx *c, bool set, const float *xy, uint32_t count,
         uint32_t prim)
{
   const struct sgxws_rt *r = c->rt;
   struct sgxws_ptr v = ring_alloc(&c->gen, count * 16, DMA_ALIGN);
   uint32_t blk[22], n = 0, code, pix, rows;

   if (!(code = clear535_code(c, 0)))
      return;
   for (unsigned i = 0; i < count; i++) {
      v.p[4 * i + 0] = fui(2.0f * xy[2 * i] / r->w - 1.0f);
      v.p[4 * i + 1] = fui(2.0f * xy[2 * i + 1] / r->h - 1.0f);
      v.p[4 * i + 2] = fui(0.0f);
      v.p[4 * i + 3] = 0;
   }
   blk[n++] = 0x0000dfc7;
   sgx_pack(&blk[n], TA_STATE_ISPA, a)
   {
      a.pass_type = SGX_TA_PASSTYPE_VIEWPORT_GENERATE;
      a.no_color_write = true;
      a.depth_func = SGX_TA_CMP_ALWAYS;
      a.depth_write_disable = true;
      a.ispb_present = true;
      a.ispc_present = true;
   }
   n++;
   blk[n++] = 0; /* no colour */
   sgx_pack(&blk[n], TA_STATE_ISPC, ispc) ispc.func = set;
   n++;
   blk[n++] = pds_word(c, c->pds_empty_p, 1);
   blk[n++] = 0x00038000;
   pix = pds_pixel(c, doutu_w0(c, code, false, 0) & ~(1u << 21), 0, NULL, NULL,
                   NULL, NULL, 0, NULL, &rows);
   blk[n++] = pds_word(c, pix, rows);
   rclip535(blk + n, r);
   n += 2;
   blk[n++] = fui(r->w * 0.5f);
   blk[n++] = fui(r->w * 0.5f);
   blk[n++] = fui(r->h * 0.5f);
   blk[n++] = fui(r->h * 0.5f);
   blk[n++] = fui(0.0f);
   blk[n++] = fui(1.0f);
   blk[n++] = 0;
   blk[n++] = 8 << 24 | 0x1000;
   blk[n++] = fui(1e-5f);
   blk[n++] = 0x00088000;
   blk[n++] = 0;
   blk[n++] = 0;
   state_block(c, blk, n, 25, 0);
   c->last_blk_n = 0;
   vdm_draw(c, prim, count, c->idx, v.va, 16, 4, c->clear_vs, 4, 8, 0, 8);
}

static void
vpgen_object(struct sgxws_ctx *c, bool set, const struct sgxws_rect *tiles,
             const float *xy, uint32_t count, uint32_t prim)
{
   if (c->dev->core->forms == SGX_FORMS_535 &&
       !SGX_OPT_BOOL("SGX535_NO_VPGEN", false)) {
      vpgen535(c, set, xy, count, prim);
      return;
   }
   struct sgxws_ptr v = ring_alloc(&c->gen, count * 8, DMA_ALIGN);
   uint32_t blk[9];

   memcpy(v.p, xy, count * 8);
   sgx_pack(&blk[0], TA_STATE_HEADER, h)
   { /* d485 */
      h.ispa = h.ispc = h.region_clip = h.outselect = h.mte = h.tsp0 = h.tsp1 =
         true;
   }
   sgx_pack(&blk[1], TA_STATE_ISPA, a)
   { /* 07e00100 */
      a.pass_type = SGX_TA_PASSTYPE_VIEWPORT_GENERATE;
      a.no_color_write = true;
      a.depth_func = SGX_TA_CMP_ALWAYS;
      a.ispc_present = true;
   }
   sgx_pack(&blk[2], TA_STATE_ISPC, ispc) ispc.func = set;
   region_clip(&blk[3], tiles->x0 / 32, (tiles->x1 - 1) / 32, tiles->y0 / 16,
               (tiles->y1 - 1) / 16);
   sgx_pack(&blk[5], TA_STATE_OUTSELECT, os) /* 4 dwords per vertex */
      os.out_dwords = 4;
   sgx_pack(&blk[6], TA_STATE_MTE, mte) /* as the clear's */
      mte.unknown_2_31 = SGX_TA_STATE_MTE_UNKNOWN_2_31_CLEAR;
   sgx_pack(&blk[7], TA_STATE_TSP0, tsp0)
   {
   }
   sgx_pack(&blk[8], TA_STATE_TSP1, tsp1)
   {
   }
   state_block(c, blk, 9, 9, 0);
   vdm_draw(c, prim, count, c->idx, v.va, 8, 2, c->vpgen_vs, 2, 4, 0,
            vertices_per_task(c->dev->core, 4));
}

/* the pixels a draw or clear may change: the clip it draws within */
static void
add_damage(struct sgxws_ctx *c)
{
   struct sgxws_rect *d = &c->damage;

   if (d->x1 <= d->x0) {
      *d = c->clip;
      return;
   }
   d->x0 = MIN2(d->x0, c->clip.x0);
   d->y0 = MIN2(d->y0, c->clip.y0);
   d->x1 = MAX2(d->x1, c->clip.x1);
   d->y1 = MAX2(d->y1, c->clip.y1);
}

/* Make r the visible pixels (STATE.md "Scissor and partial viewports"): reset
 * the bits over the whole target within the old rectangle's tiles, and set
 * them over r, which leaves r's tiles as the region clip the draws inherit.
 * Going back to the whole target is the same with r the whole target. */
static void
apply_clip(struct sgxws_ctx *c, const struct sgxws_rect *r)
{
   const struct sgxws_rt *s = c->rt;
   float tri[6] = {0, 0, 2.0f * s->w, 0, 0, 2.0f * s->h};
   float strip[8] = {(float)r->x0, (float)r->y0, (float)r->x1, (float)r->y0,
                     (float)r->x0, (float)r->y1, (float)r->x1, (float)r->y1};

   if (!memcmp(r, &c->clip, sizeof(*r)))
      return;
   vpgen_object(c, false, &c->clip, tri, 3, SGXWS_TRIANGLES);
   vpgen_object(c, true, r, strip, 4, SGXWS_TRIANGLE_STRIP);
   c->clip = *r;
}

/* A clear: one triangle over the whole surface with the iterated colour.
 * wmask: the colour bytes written (B b0, G b1, R b2, A b3; 0xf all, 0 none:
 * GL's glColorMask, which gallium hands the clear).  stencil: the value to
 * clear to, -1 to leave it (the clear object gets ISPC 0e0200ff: always,
 * zpass = replace, the value as its reference) */
/* SGX535 draw block region clip (whole surface, in tiles). SGX535_RCSWAP=1:
 * y in the first word, x in the second (bring-up test) */
static void
rclip535(uint32_t *w, const struct sgxws_rt *r)
{
   if (SGX_OPT_BOOL("SGX535_RCSWAP", false)) {
      w[0] = 0x80000000 | (r->n.yt - 1);
      w[1] = r->n.xt - 1;
   } else {
      w[0] = 0x80000000 | (r->n.xt - 1);
      w[1] = r->n.yt - 1;
   }
}

/* SGX535 pixel program limm o0, #argb [end], one per colour (bg535's form) */
static uint32_t
clear535_code(struct sgxws_ctx *c, uint32_t argb)
{
   unsigned n = MIN2(c->clear535_n, ARRAY_SIZE(c->clear535_code)), slot;
   uint32_t w[4] = {argb & 0x1fffff,
                    0xfca00000 | ((argb >> 21) & 0x1f) << 4 | (argb >> 26) << 12 |
                       1 /* o bank */ | 0x40000 /* end */,
                    0, 0xf8000140};

   for (unsigned i = 0; i < n; i++)
      if (c->clear535_code[i] && c->clear535_argb[i] == argb)
         return c->clear535_code[i];
   slot = c->clear535_n++ % ARRAY_SIZE(c->clear535_code);
   /* the frame being recorded may still use the one it replaces */
   sgxws_code_free(c, c->clear535_code[slot]);
   c->clear535_argb[slot] = argb;
   c->clear535_code[slot] = sgxws_usse_upload(c, false, w, 2, NULL, 0);
   return c->clear535_code[slot];
}

/* SGX535 clear: the full-surface triangle in Apple's 22-dword draw block
 * (the triangle's, sgxws_draw), the colour a constant of the pixel program.
 * The 545 form (colour iterated from the vertices into copy_fs) draws nothing
 * on the 535, in sgxgen too. The vertices are in clip space (sgxws_clear). */
static int
clear535(struct sgxws_ctx *c, uint32_t argb, bool zwrite, unsigned wmask,
         int stencil, uint32_t vb)
{
   const struct sgxws_rt *r = c->rt;
   uint32_t blk[22], n = 0, code, prim, rows;

   if (!(code = clear535_code(c, argb)))
      return -ENOMEM;
   blk[n++] = 0x0000dfc7;
   sgx_pack(&blk[n], TA_STATE_ISPA, a)
   {
      a.depth_func = SGX_TA_CMP_ALWAYS;
      a.depth_write_disable = !zwrite;
      a.no_color_write = !(wmask & 0xf);
      a.ispb_present = true;
      a.ispc_present = true; /* always in this block */
      a.stencil_ref = stencil >= 0 ? stencil & 0xff : 0;
   }
   n++;
   /* the draw block's colour mask: R8 G4 B2 A1 at b4 */
   blk[n++] = ((wmask & 4 ? 8 : 0) | (wmask & 2 ? 4 : 0) | (wmask & 1 ? 2 : 0) |
               (wmask & 8 ? 1 : 0)) << 4;
   /* ISPC: Apple's always / keep; a stencil clear replaces with the
    * reference (0e0200ff, the 545 clear's) */
   if (stencil >= 0) {
      sgx_pack(&blk[n], TA_STATE_ISPC, ispc)
      {
         ispc.func = SGX_TA_CMP_ALWAYS;
         ispc.zpass = SGX_TA_STENCILOP_REPLACE;
         ispc.write_mask = 0xff;
      }
      n++;
   } else {
      blk[n++] = 0x0e000000;
   }
   blk[n++] = pds_word(c, c->pds_empty_p, 1);
   /* the background's size word: limm reads no input (PIXELSIZE 0) */
   blk[n++] = 0x00038000;
   /* a lone DOUTU: no PDSDMADEPENDENCY */
   prim = pds_pixel(c, doutu_w0(c, code, false, 0) & ~(1u << 21), 0, NULL,
                    NULL, NULL, NULL, 0, NULL, &rows);
   blk[n++] = pds_word(c, prim, rows);
   rclip535(blk + n, r);
   n += 2;
   /* translate, scale: x, y from [-1, 1] to the surface, z as is */
   blk[n++] = fui(r->w * 0.5f);
   blk[n++] = fui(r->w * 0.5f);
   blk[n++] = fui(r->h * 0.5f);
   blk[n++] = fui(r->h * 0.5f);
   blk[n++] = fui(0.0f);
   blk[n++] = fui(1.0f);
   blk[n++] = 0;
   blk[n++] = 8 << 24 | 0x1000; /* clear_vs: xyzw + 4 colour dwords */
   blk[n++] = fui(1e-5f);
   blk[n++] = 0x00088000;
   blk[n++] = 0;
   blk[n++] = 0;
   assert(n == 22);
   state_block(c, blk, n, 25, 0);
   /* the draw path skips identical blocks: this one isn't it */
   c->last_blk_n = 0;
   vdm_draw(c, SGXWS_TRIANGLES, 3, c->idx, vb, 16, 4, c->clear_vs, 4, 8, 0, 8);
   c->draws++;
   add_damage(c);
   return 0;
}

int
sgxws_clear(struct sgxws_ctx *c, const float rgba[4], float depth,
            bool write_depth, unsigned wmask, int stencil)
{
   const struct sgxws_rt *s = c->rt;
   struct sgxws_ptr v;
   uint32_t argb =
      u8(rgba[3]) << 24 | u8(rgba[0]) << 16 | u8(rgba[1]) << 8 | u8(rgba[2]);
   float xy[3][2] = {{0, 0}, {2.0f * s->w, 0}, {0, 2.0f * s->h}};
   struct sgxws_rect all = {0, 0, s->w, s->h};
   uint32_t blk[13], n = 0;
   int e;

   /* a render that loads its depth (ZLS) doesn't start at 1.0 */
   bool zwrite =
      write_depth && (depth != 1.0f || c->draws || c->target.zls_load);

   /* nothing to write: no colour, and the depth a fresh render starts with */
   if (!(wmask & 0xf) && !zwrite && stencil < 0)
      return 0;
   if ((e = make_room(c, 3 * 16)))
      return e;
   apply_clip(c, &all);
   v = ring_alloc(&c->gen, 3 * 16, DMA_ALIGN);
   for (int i = 0; i < 3; i++) {
      v.p[4 * i + 0] = f32(xy[i][0]);
      v.p[4 * i + 1] = f32(xy[i][1]);
      v.p[4 * i + 2] = f32(depth);
      v.p[4 * i + 3] = argb;
   }
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* the 535's MTE clips in clip space (w = 1): pixel coordinates are
       * clipped to [-1, 1], one pixel. A clip-space triangle covering it all,
       * the viewport (clear535) maps it to the surface */
      static const float cxy[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};

      for (int i = 0; i < 3; i++) {
         v.p[4 * i + 0] = f32(cxy[i][0]);
         v.p[4 * i + 1] = f32(cxy[i][1]);
      }
      return clear535(c, argb, zwrite, wmask, stencil, v.va);
   }
   /* TA state block: ISPA ISPB PDS region-clip output-select MTE TSP (header
    * 0xd4c3) */
   sgx_pack(&blk[n++], TA_STATE_HEADER, h)
   {
      h.ispa = h.ispb = h.pds = h.region_clip = h.outselect = h.mte = h.tsp0 =
         h.tsp1 = true;
      h.ispc = stencil >= 0;
   }
   /* always; depth write for a depth clear, except to the background depth
    * (1.0) before anything was drawn in a render that doesn't load depth */
   sgx_pack(&blk[n++], TA_STATE_ISPA, a)
   {
      a.depth_func = SGX_TA_CMP_ALWAYS;
      a.depth_write_disable = !zwrite;
      a.no_color_write = !(wmask & 0xf);
      a.ispb_present = true;
      if (stencil >= 0) {
         a.ispc_present = true;
         a.stencil_ref = stencil & 0xff;
      }
   }
   /* ISPB: colour mask (R8 G4 B2 A1, from the byte mask) */
   sgx_pack(&blk[n++], TA_STATE_ISPB, b) b.color_mask =
      (wmask & 4 ? 8 : 0) | (wmask & 2 ? 4 : 0) | (wmask & 1 ? 2 : 0) |
      (wmask & 8 ? 1 : 0);
   if (stencil >= 0) {
      sgx_pack(&blk[n++], TA_STATE_ISPC, ispc)
      { /* 0e0200ff */
         ispc.func = SGX_TA_CMP_ALWAYS;
         ispc.zpass = SGX_TA_STENCILOP_REPLACE;
         ispc.write_mask = 0xff;
      }
   }
   blk[n++] = pds_word(c, c->pds_empty_p, 1);
   blk[n++] = pds_sizeinfo(1, 0, 0);
   blk[n++] = pds_word(
      c, (wmask & 0xf) == 0xf ? c->clear_pds : clear_pds_masked(c, wmask & 0xf),
      2);
   region_clip(&blk[n], 0, s->n.xt - 1, 0, s->n.yt - 1); /* the whole surface */
   n += 2;
   sgx_pack(&blk[n++], TA_STATE_OUTSELECT, os)
   {
      os.out_dwords = 8; /* [D] */
      os.unknown_11_13 = SGX_TA_STATE_OUTSELECT_UNKNOWN_11_13_CLEAR;
   }
   sgx_pack(&blk[n++], TA_STATE_MTE, mte) mte.unknown_2_31 =
      SGX_TA_STATE_MTE_UNKNOWN_2_31_CLEAR;
   sgx_pack(&blk[n++], TA_STATE_TSP0, tsp0) /* one 4-component set */
      tsp0.set0 = 5;
   sgx_pack(&blk[n++], TA_STATE_TSP1, tsp1)
   {
   }
   state_block(c, blk, n, n, (n - 1) & 3);
   vdm_draw(c, SGXWS_TRIANGLES, 3, c->idx, v.va, 16, 4, c->clear_vs, 4, 8, 0,
            8);
   c->draws++;
   add_damage(c);
   return 0;
}

static uint32_t
ispa(const struct sgxws_state *st, uint32_t prim, unsigned face)
{
   uint32_t w;

   sgx_pack(&w, TA_STATE_ISPA, a)
   {
      a.ispb_present = true;
      a.pass_type = st->pass_type & 7;
      /* a line list as a triangle object draws nothing */
      if (prim == SGXWS_LINES)
         a.objtype = SGX_TA_OBJTYPE_LINE;
      else if (prim == SGXWS_POINTS)
         a.objtype = st->sprite ? SGX_TA_OBJTYPE_SPRITE : SGX_TA_OBJTYPE_POINT;
      if (st->stencil) {
         a.ispc_present = true;
         a.stencil_ref = st->stencil_ref[face];
         a.two_sided = st->two_sided;
      }
      /* depth off: always, no write */
      a.depth_func =
         st->depth_func ? st->depth_func - 0x200 : SGX_TA_CMP_ALWAYS;
      a.depth_write_disable = !st->depth_func || !st->depth_write;
   }
   return w;
}

uint32_t
sgxws_ispa535(const struct sgxws_state *st, unsigned prim)
{
   return ispa(st, prim, 0) | 0x100;
}

/* MTE cull (STATE.md section 3): with gallium's front_ccw (st flips it for a
 * y-down window), 1 culls back faces of a CCW-front draw, 2 front faces
 * [D: cull back, front, and back with a CW front] */
static uint32_t
mte_ctrl(const struct sgxws_state *st)
{

   uint32_t w;

   sgx_pack(&w, TA_STATE_MTE, mte)
   {
      if (st->cull == SGXWS_BACK)
         mte.cull = st->front_ccw ? SGX_TA_CULL_CW : SGX_TA_CULL_CCW;
      else if (st->cull == SGXWS_FRONT)
         mte.cull = st->front_ccw ? SGX_TA_CULL_CCW : SGX_TA_CULL_CW;
      mte.unknown_2_31 = SGX_TA_STATE_MTE_UNKNOWN_2_31_DRAW;
   }
   return w;
}

static int kick_ta(struct sgxws_ctx *c);

/* uniform block i of a draw in this frame's general ring: a copy of its own,
 * or the one an earlier draw of the frame made of the same key (sgxws_ubo);
 * sgxws_draw has made the room (mem_bytes). Its address */
static uint32_t
ubo_copy(struct sgxws_ctx *c, const struct sgxws_draw *d, unsigned i,
         const uint32_t *done)
{
   const struct sgxws_ubo *b = &d->ubos[i];
   struct sgxws_ptr p;

   /* the vertex and fragment programs reading one block */
   for (unsigned j = 0; j < i; j++)
      if (d->ubos[j].data == b->data && d->ubos[j].bytes == b->bytes &&
          d->ubos[j].key == b->key)
         return done[j];
   if (b->key)
      for (unsigned j = 0; j < c->n_ubo_copy; j++)
         if (c->ubo_copy[j].key == b->key && c->ubo_copy[j].data == b->data &&
             c->ubo_copy[j].bytes == b->bytes)
            return c->ubo_copy[j].va;
   /* whole vec4s, a block cut short padded with zeros (the compiler's loads
    * read vec4s) */
   uint32_t room = (b->bytes + 15) & ~15u;

   p = ring_alloc(&c->gen, room ? room : 16, 16);
   memset(p.p, 0, room ? room : 16);
   memcpy(p.p, b->data, b->bytes);
   if (b->key) {
      unsigned j = c->ubo_copy_next;

      c->ubo_copy_next = (j + 1) % 16;
      c->n_ubo_copy = MAX2(c->n_ubo_copy, j + 1);
      c->ubo_copy[j].key = b->key;
      c->ubo_copy[j].data = b->data;
      c->ubo_copy[j].bytes = b->bytes;
      c->ubo_copy[j].va = p.va;
   }
   return p.va;
}

int
sgxws_draw(struct sgxws_ctx *c, const struct sgxws_draw *d)
{
   const struct sgxws_state *st = d->state;
   const struct sgxws_prog *vs = d->vs, *fs = d->fs;
   uint32_t blk[23], n = 0, rows, sec, prim, vrows, ispb;
   uint32_t vw = vs->attr_dwords * 4, vsec_dwords = 10 + vs->const_dwords;
   uint32_t idx = c->idx, n_idx = d->count, idx_bytes = 0;
   uint32_t mem_bytes = ((d->vs_mem.dwords * 4 + 15) & ~15u) +
                        ((d->fs_mem.dwords * 4 + 15) & ~15u);
   struct sgxws_ptr v = {0}, u, vsec, vmem = {0}, fmem = {0};
   uint32_t ubo_va[SGXWS_MAX_UBOS];
   bool fs_ubos = false;
   struct sgxws_fetch fetch[SGXWS_MAX_FETCH];
   int e;

   if (d->n_ubos > SGXWS_MAX_UBOS)
      return -E2BIG;
   for (unsigned i = 0; i < d->n_ubos; i++) {
      mem_bytes += (d->ubos[i].bytes + 15) & ~15u;
      fs_ubos |= d->ubos[i].fs && d->ubos[i].sa >= 0;
   }
   if ((e = depth_bias(c, st)))
      return e;
   if (d->n_fetch) {
      uint32_t block_bytes = 0, block_va[8];
      unsigned nd = 0;

      if (d->n_fetch > SGXWS_MAX_FETCH || d->n_blocks > 8)
         return -E2BIG;
      for (unsigned i = 0; i < d->n_fetch; i++)
         nd += 1 + (d->fetch[i].defaults && d->fetch[i].dwords < 4);
      if (nd > SGXWS_MAX_FETCH)
         return -E2BIG;
      for (unsigned b = 0; b < d->n_blocks; b++)
         block_bytes += (d->blocks[b].bytes + DMA_ALIGN - 1) & ~(DMA_ALIGN - 1);
      if (d->indices) {
         if (d->n_indices > SGXWS_MAX_INDICES)
            return -E2BIG;
         n_idx = d->n_indices;
         idx_bytes = (n_idx * 2 + 15) & ~15u;
      } else if (d->idx_va) {
         /* an index buffer in device memory, as it is */
         if (d->n_indices > SGXWS_MAX_INDICES)
            return -E2BIG;
         n_idx = d->n_indices;
         idx = d->idx_va;
      } else if (d->count > c->idx_count) {
         return -E2BIG;
      }
      if ((e = make_room(c, block_bytes + vsec_dwords * 4 + idx_bytes +
                               mem_bytes + DMA_ALIGN)))
         return e;
      for (unsigned b = 0; b < d->n_blocks; b++) {
         struct sgxws_ptr bp = ring_alloc(
            &c->gen, d->blocks[b].bytes ? d->blocks[b].bytes : 4, DMA_ALIGN);

         memcpy(bp.p, d->blocks[b].cpu, d->blocks[b].bytes);
         block_va[b] = bp.va;
      }
      for (unsigned i = 0; i < d->n_fetch; i++) {
         fetch[i] = d->fetch[i];
         if (fetch[i].block) {
            if (fetch[i].block > d->n_blocks)
               return -EINVAL;
            fetch[i].va += block_va[fetch[i].block - 1];
         }
      }
      if (d->indices) {
         struct sgxws_ptr ip = ring_alloc(&c->gen, idx_bytes, 16);

         memcpy(ip.p, d->indices, n_idx * 2);
         idx = ip.va;
      }
   } else if (d->verts_va) {
      if (d->idx_va) {
         if (d->n_indices > SGXWS_MAX_INDICES)
            return -E2BIG;
         n_idx = d->n_indices;
         idx = d->idx_va;
      } else if (d->count > c->idx_count) {
         return -E2BIG;
      }
      if ((e = make_room(c, vsec_dwords * 4 + mem_bytes + DMA_ALIGN)))
         return e;
      v.va = d->verts_va;
      v.p = NULL;
   } else {
      if (d->indices) {
         if (d->n_indices > SGXWS_MAX_INDICES)
            return -E2BIG;
         n_idx = d->n_indices;
         idx_bytes = (n_idx * 2 + 15) & ~15u;
      } else if (d->count > c->idx_count) {
         return -E2BIG;
      }
      if ((e = make_room(c, d->count * vw + vsec_dwords * 4 + idx_bytes +
                               mem_bytes + DMA_ALIGN)))
         return e;
      v = ring_alloc(&c->gen, d->count * vw, DMA_ALIGN);
      memcpy(v.p, d->verts, d->count * vw);
      if (d->indices) {
         struct sgxws_ptr ip = ring_alloc(&c->gen, idx_bytes, 16);

         memcpy(ip.p, d->indices, n_idx * 2);
         idx = ip.va;
      }
   }

   /* the constants in memory, in this frame's general ring: a block no
    * earlier draw of the frame used */
   if (d->vs_mem.dwords) {
      vmem = ring_alloc(&c->gen, d->vs_mem.dwords * 4, 16);
      memcpy(vmem.p, d->vs_mem.words, d->vs_mem.dwords * 4);
   }
   if (d->fs_mem.dwords) {
      fmem = ring_alloc(&c->gen, d->fs_mem.dwords * 4, 16);
      memcpy(fmem.p, d->fs_mem.words, d->fs_mem.dwords * 4);
   }
   /* the uniform blocks, after any submit make_room made (a copy names
    * this frame's memory), then their addresses in the memory blocks */
   for (unsigned i = 0; i < d->n_ubos; i++)
      ubo_va[i] = ubo_copy(c, d, i, ubo_va);
   for (unsigned i = 0; i < d->n_ubos; i++) {
      const struct sgxws_ubo *b = &d->ubos[i];
      struct sgxws_ptr *m = b->fs ? &fmem : &vmem;

      if (b->mem && m->p &&
          b->mem < (b->fs ? d->fs_mem.dwords : d->vs_mem.dwords))
         m->p[b->mem] = ubo_va[i];
   }

   /* fragment: the constants and the secondary program that DMAs them, then
    * the primary program that runs the shader */
   /* perf 2026-12-14 (SGX_PERF_FSCACHE, default on): the slot's recent
    * fragment constant blocks with the secondary programs that DMA them,
    * by contents and task: a draw whose constants an earlier draw of the
    * frame had (not only the last one) names the same program, so its TA
    * state block can be the same too (skipped, or SGX_PERF_STCACHE's) */
   bool fsc = false, fsc_hit = false;
   uint32_t sec_task = 0;

   if (fs->sec_dwords) {
      sec_task = doutu_w0(c, fs->sec ? fs->sec : c->sec_wait, false, fs->sec_temps);
      fsc = !d->fs_mem.dwords && !fs_ubos && !c->dev->state_always &&
            fs->sec_dwords <= ARRAY_SIZE(c->fsc[0].k) &&
            SGX_PERF_SWITCH("SGX_PERF_FSCACHE", true);
      for (unsigned i = 0; fsc && i < c->n_fsc; i++) {
         if (c->fsc[i].dwords == fs->sec_dwords && c->fsc[i].task == sec_task &&
             c->fsc[i].u535 == fs->uniform535 &&
             !memcmp(c->fsc[i].k, d->fs_consts, fs->sec_dwords * 4)) {
            sec = c->fsc[i].prog;
            rows = c->fsc[i].rows;
            c->perf_fsc_hits++;
            fsc_hit = true;
            break;
         }
      }
   }
   if (fsc_hit) {
      /* (sec, rows: an earlier draw's) */
   } else if (fs->sec_dwords) {
      /* the frame's last block again when the constants are (a memory
       * block's address is new each draw) */
      if (!d->fs_mem.dwords && !fs_ubos && c->last_u_va &&
          !c->dev->state_always &&
          c->last_u_dwords == fs->sec_dwords &&
          !memcmp(c->last_u, d->fs_consts, fs->sec_dwords * 4)) {
         u.va = c->last_u_va;
      } else {
         u = ring_alloc(&c->pds_pix, fs->sec_dwords * 4, DMA_ALIGN);
         memcpy(u.p, d->fs_consts, fs->sec_dwords * 4);
         if (fs->uniform535) {
            /* SGX535: the colour packed on the CPU (the 545's secondary pck
             * pair: the second pck never writes back); R b16 G b8 B b0 A b24 */
            const uint32_t *h = d->fs_consts + SGXWS_FS_UNIFORM_OFF;
            uint32_t pk = 0;

            for (unsigned ch = 0; ch < 4; ch++) {
               float v = _mesa_half_to_float((h[ch / 2] >> (16 * (ch & 1))) & 0xffff);
               uint32_t b8 = (uint32_t)(CLAMP(v, 0.0f, 1.0f) * 255.0f + 0.5f);

               pk |= b8 << (ch == 3 ? 24 : 16 - 8 * ch);
            }
            u.p[SGXWS_FS_UNIFORM_OFF] = pk;
         }
         for (unsigned j = 0; j < d->fs_mem.n_bases && d->fs_mem.dwords; j++)
            u.p[d->fs_mem.base[j]] = fmem.va + 512 * j;
         for (unsigned i = 0; i < d->n_ubos; i++)
            if (d->ubos[i].fs && d->ubos[i].sa >= 0 &&
                (unsigned)d->ubos[i].sa < fs->sec_dwords)
               u.p[d->ubos[i].sa] = ubo_va[i];
         c->last_u_va = 0;
         if (!d->fs_mem.dwords && !fs_ubos) {
            if (c->last_u_cap < fs->sec_dwords) {
               uint32_t *m = realloc(c->last_u, fs->sec_dwords * 4);

               if (m) {
                  c->last_u = m;
                  c->last_u_cap = fs->sec_dwords;
               }
            }
            if (c->last_u_cap >= fs->sec_dwords) {
               memcpy(c->last_u, d->fs_consts, fs->sec_dwords * 4);
               c->last_u_dwords = fs->sec_dwords;
               c->last_u_va = u.va;
            }
         }
      }
      /* a task that waits for the DMA (wdf) before it ends: the empty task
       * here locks the GPU up */
      sec = pds_dma_task(c, &c->pds_pix, u.va, fs->sec_dwords, sec_task, 4,
                         &rows);
      if (fsc) {
         unsigned i = c->n_fsc < ARRAY_SIZE(c->fsc) ? c->n_fsc++
                                                     : c->fsc_next++ % ARRAY_SIZE(c->fsc);

         memcpy(c->fsc[i].k, d->fs_consts, fs->sec_dwords * 4);
         c->fsc[i].dwords = fs->sec_dwords;
         c->fsc[i].task = sec_task;
         c->fsc[i].u535 = fs->uniform535; /* (its block is packed: not the constants) */
         c->fsc[i].prog = sec;
         c->fsc[i].rows = rows;
      }
   } else {
      sec = c->pds_empty_p;
      rows = 1;
   }
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* the scissor: viewport-generate objects (vpgen535) as the 545's */
      if (!SGX_OPT_BOOL("SGX535_NO_VPGEN", false))
         apply_clip(c, &st->clip);
      /* Apple's 535 draw block (iOS capture cap-tri, r_00176000 +0x1e0):
       * header 0xdfc7, ISPA | 0x100, ISPB colour mask, 0x0e000000, secondary
       * PDS, size word 0x00078000, primary PDS, region clip x/y (tiles),
       * viewport (6), 0, output select (dwords << 24 | 0x1000), W clamp, MTE
       * 0x00088000, TSP 0, 0. TODO: textures (Apple's DOUTT PDS, size
       * 0x1e078001), blend (sop2 in o0, ISPA b25), stencil, scissor, cull */
      const struct sgxws_rt *r = c->rt;

      blk[n++] = 0x0000dfc7;
      blk[n++] = ispa(st, d->prim, 0) | 0x100;
      blk[n++] = (st->color_mask & 0xf) << 4;
      /* ISPC (ISPA b8 says it's there): Apple's 0x0e000000 = always, keep.
       * TODO: two-sided stencil (the 545's ispa2/ispb2/ispc2 words) */
      blk[n++] = st->stencil ? st->ispc[0] : 0x0e000000;
      blk[n++] = pds_word(c, sec, rows);
      /* PDS size word (535, REG-AUDIT 9): PIXELSIZE b0-6 in dwords,
       * USE_SEC_EXEC b15, USETASKSIZE b16-17 = 3, SECATTRSIZE b18-24
       * (Apple's uniform: 1 with sa5 read; taken as units of 4 like the 545's,
       * which never declares too few), PDSTASKSIZE b25-29 (Apple's textured
       * program: 0xf). Apple's uniform word 0x00078000 declared too few
       * secondaries for a compiled program (sa9) and no pixel input for an
       * iterated one (that locked the 3D up). */
      blk[n++] = ((fs->pa_dwords + (uint32_t)SGX_OPT_NUM("SGX535_PA_EXTRA", 0)) & 0x7f) |
                 0x8000 | 3u << 16 |
                 MIN2((fs->sec_dwords + 3) >> 2, 0x7fu) << 18 |
                 (fs->n_douti ? (uint32_t)SGX_OPT_NUM("SGX535_PSIZE", 0xf) << 25 : 0);
      c->pix535_code_va = fs->code;
      prim = pds_pixel(c, doutu_w0(c, fs->code, false, fs->temps), 0,
                       fs->douti, fs->douti_tex, fs->douti_t3_clr,
                       fs->douti_t3_set, fs->n_douti, d->tex, &rows);
      blk[n++] = pds_word(c, prim, rows);
      rclip535(blk + n, r);
      n += 2;
      for (unsigned i = 0; i < 3; i++) {
         blk[n++] = fui(st->vp_translate[i]);
         blk[n++] = fui(st->vp_scale[i]);
      }
      blk[n++] = 0;
      /* output select (Apple: out_dwords << 24 | 0x1000) + the 545's point
       * size (b8: the last output is gl_PointSize) and user clip planes
       * (b0-5); SGX535_OUTSEL_OR adds bits (bring-up) */
      blk[n++] = (vs->out_dwords << 24 | 0x1000 | (vs->point_size ? 0x100u : 0) |
                  (vs->clip_planes & 0x3f)) |
                 (uint32_t)SGX_OPT_NUM("SGX535_OUTSEL_OR", 0);
      blk[n++] = fui(1e-5f);
      /* MTE: Apple's 0x00088000 with the cull mode in b0-1 (the 545's field) */
      blk[n++] = (uint32_t)SGX_OPT_NUM("SGX535_MTE", 0x00088000 | (mte_ctrl(st) & 3));
      /* TSP: per set masks (tsp535), the F16 sets (Apple: vec4 F16 set 0
       * = 7, 1; a texcoord vec2 = 1, 1) */
      blk[n++] = tsp535(vs->tsp_sizes);
      blk[n++] = SGX_OPT_NUM("SGX535_TSP1", vs->tsp_prec | d->tsp_f16);
      if (SGX_ENV("SGX_DUMP_PDS")) {
         fprintf(stderr, "BLK535");
         for (unsigned k = 0; k < n; k++) fprintf(stderr, " %08x", blk[k]);
         fprintf(stderr, "\n");
      }
      if (c->dev->state_always || c->last_blk_n != n ||
          memcmp(c->last_blk, blk, n * 4)) {
         state_block(c, blk, n, 25, 0);
         c->state_sent++;
      } else {
         c->state_skipped++;
      }
      goto vsec_part;
   }
   apply_clip(c, &st->clip);
   /* ISPB: line width * 16 (1.0 when the draw doesn't say), colour mask,
    * depth bias */
   sgx_pack(&ispb, TA_STATE_ISPB, b)
   {
      b.depth_bias = st->depth_bias;
      b.line_width = st->line_width > 15.9f ? 255u
                     : st->line_width > 1.0f
                        ? (uint32_t)(st->line_width * 16.0f)
                        : 16u;
      b.color_mask = st->color_mask & 0xf;
   }
   n++; /* the header, below */
   blk[n++] = ispa(st, d->prim, 0);
   blk[n++] = ispb;
   if (st->stencil) {
      blk[n++] = st->ispc[0];
      if (st->two_sided) {
         blk[n++] = ispa(st, d->prim, 1);
         blk[n++] = ispb;
         blk[n++] = st->ispc[1];
      }
   }
   blk[n++] = pds_word(c, sec, rows);
   /* PDS middle word: the fragment program's primary attributes in units
    * of 4 dwords, the secondaries [D]; b25-28 = 12 divided by the units
    * [D: 0-5 vec4 varyings give units 1 1 1 2 2 3, b25-28 12 12 6 6 4; 0xb
    * with one unit works too]. A program with more attributes than the word
    * declares locks the GPU up (two F32 vec4 varyings). */
   {
      unsigned units = fs->pa_dwords > 4 ? (fs->pa_dwords + 3) / 4 : 1,
               per = 12 / units;

      blk[n++] = fs->pds_middle ? fs->pds_middle
                                : pds_sizeinfo(units, fs->sec_dwords,
                                               per < 0xb ? per : 0xbu);
   }
   /* DOUTU word 1: the program has plain iterations, samples (PDS.md) */
   {
      bool iter = false, smp = false;

      for (unsigned i = 0; i < fs->n_douti; i++) {
         iter |= fs->douti[i].iterate;
         smp |= fs->douti_tex[i] != 0;
      }
      prim = pds_pixel(c, doutu_w0(c, fs->code, false, fs->temps),
                       doutu_w1_pixel(iter, smp), fs->douti, fs->douti_tex,
                       fs->douti_t3_clr, fs->douti_t3_set, fs->n_douti, d->tex,
                       &rows);
   }
   blk[n++] = pds_word(c, prim, rows);
   /* viewport: gallium's transform [C x offset, D rest] */
   sgx_pack(&blk[n], TA_STATE_VIEWPORT, vp)
   {
      vp.x_offset = st->vp_translate[0];
      vp.x_scale = st->vp_scale[0];
      vp.y_offset = st->vp_translate[1];
      vp.y_scale = st->vp_scale[1];
      vp.z_offset = st->vp_translate[2];
      vp.z_scale = st->vp_scale[2];
   }
   n += SGX_TA_STATE_VIEWPORT_length;
   blk[n++] = 0; /* header 0x200 */
   sgx_pack(&blk[n++], TA_STATE_OUTSELECT, os)
   {
      os.out_dwords = vs->out_dwords;
      os.unknown_11_13 = vs->colour
                            ? SGX_TA_STATE_OUTSELECT_UNKNOWN_11_13_DRAW_COLOUR
                            : SGX_TA_STATE_OUTSELECT_UNKNOWN_11_13_DRAW;
      os.point_size = vs->point_size;
      os.clip_planes = vs->clip_planes;
   }
   sgx_pack(&blk[n++], TA_STATE_WCLAMP, wc) wc.value = 1e-5f;
   blk[n++] = mte_ctrl(st);
   blk[n++] = vs->tsp_sizes; /* TSP0, TSP1: the vertex program's */
   blk[n++] = vs->tsp_prec | d->tsp_f16;
   sgx_pack(&blk[0], TA_STATE_HEADER, h)
   {
      h.ispa = h.ispb = h.pds = h.viewport = h.unknown_word = h.outselect =
         h.wclamp = h.mte = true;
      h.tsp0 = h.tsp1 = true;
      h.ispc = st->stencil;
      h.ispa2 = h.ispb2 = h.ispc2 = st->stencil && st->two_sided;
   }
   /* a draw's block is DMAed as 25 dwords (kind 0), the 22-word two-sided one
    * as 27 (kind 2) [D]; the header says where it ends. 25 for the two-sided
    * block draws nothing or the wrong colours from run to run (dEQP
    * fragment_ops.random; 27 and 28 draw it, 24 and 25 don't) */
   {
      uint32_t dma = n + 5 > 25 ? n + 5 : 25;

      /* the MTE has it from the last draw: no new state (a block per draw
       * costs the TA in every tile the draw touches). SGX_STATE_ALWAYS=1
       * sends it anyway */
      if (c->dev->state_always || c->last_blk_n != n ||
          memcmp(c->last_blk, blk, n * 4)) {
         state_block(c, blk, n, dma, (dma - 1) & 3);
         c->state_sent++;
      } else {
         c->state_skipped++;
      }
   }

vsec_part:;
   /* vertex secondary attributes: the block's own address, then the driver
    * constants 2/255, 1/255, 2/65535, 1/65535 [D], then the shader's constants
    * from sa10 (the compiler's convention) */
   /* perf 2026-12-14 (SGX_PERF_VSEC, default on): the frame's last block
    * and its DMA program again when the constants are the same and nothing
    * in it is an address of this draw's (memory constants, uniform blocks);
    * the fragment constants' last_u_va does the same */
   bool vs_addr = d->vs_mem.dwords != 0;

   for (unsigned i = 0; i < d->n_ubos; i++)
      vs_addr |= !d->ubos[i].fs && d->ubos[i].sa >= 0;
   bool vreuse = !vs_addr && !c->dev->state_always &&
                 SGX_PERF_SWITCH("SGX_PERF_VSEC", true);

   if (vreuse && c->last_vsec_va && c->last_vsec_dwords == vsec_dwords &&
       (!vs->const_dwords ||
        !memcmp(c->last_vsec, d->vs_consts, vs->const_dwords * 4))) {
      sec = c->last_vsec_prog;
      vrows = c->last_vsec_rows;
      c->perf_vsec_hits++;
   } else {
      vsec = ring_alloc(&c->pds_vtx, vsec_dwords * 4, DMA_ALIGN);
      memset(vsec.p, 0, 40);
      vsec.p[0] = vsec.va;
      vsec.p[2] = f32(2.0f / 255);
      vsec.p[3] = f32(1.0f / 255);
      vsec.p[4] = f32(2.0f / 65535);
      vsec.p[5] = f32(1.0f / 65535);
      if (vs->const_dwords)
         memcpy(vsec.p + 10, d->vs_consts, vs->const_dwords * 4);
      for (unsigned j = 0; j < d->vs_mem.n_bases && d->vs_mem.dwords; j++)
         vsec.p[10 + d->vs_mem.base[j]] = vmem.va + 512 * j;
      for (unsigned i = 0; i < d->n_ubos; i++)
         if (!d->ubos[i].fs && d->ubos[i].sa >= 0 &&
             (unsigned)d->ubos[i].sa < vs->const_dwords)
            vsec.p[10 + d->ubos[i].sa] = ubo_va[i];
      sec = pds_dma_task(c, &c->pds_vtx, vsec.va, vsec_dwords,
                         doutu_w0(c, c->empty_v, true, 0), 0, &vrows);
      c->last_vsec_va = 0;
      if (vreuse) {
         if (c->last_vsec_cap < vs->const_dwords) {
            uint32_t *m = realloc(c->last_vsec, vs->const_dwords * 4);

            if (m) {
               c->last_vsec = m;
               c->last_vsec_cap = vs->const_dwords;
            }
         }
         if (c->last_vsec_cap >= vs->const_dwords) {
            if (vs->const_dwords)
               memcpy(c->last_vsec, d->vs_consts, vs->const_dwords * 4);
            c->last_vsec_dwords = vsec_dwords;
            c->last_vsec_va = vsec.va;
            c->last_vsec_prog = sec;
            c->last_vsec_rows = vrows;
         }
      }
   }
   vdm_state(c, SGX_VDMCTRL_BLOCK_TYPE_PDS_STATE, sec, vrows,
             SGX_VDMCTRL_STATE_KIND_DMA, vsec_dwords, 0);

   c->gpu_indices += n_idx;
   c->gpu_verts += d->count;
   if (d->n_fetch)
      vdm_fetch(c, d->prim, n_idx, idx, fetch, d->n_fetch, vs->code,
                vs->in_dwords, vs->out_dwords, vs->temps,
                vertices_per_task(c->dev->core, vs->out_dwords));
   else
      vdm_draw(c, d->prim, n_idx, idx, v.va, vw, vs->attr_dwords, vs->code,
               vs->in_dwords, vs->out_dwords, vs->temps,
               vertices_per_task(c->dev->core, vs->out_dwords));
   c->draws++;
   add_damage(c);
   /* SGX_TA_SPLIT: the GPU tiles what is recorded while the rest is */
   if (c->dev->ta_split && ++c->seg_draws >= c->dev->ta_split)
      return kick_ta(c);
   return 0;
}

/* ------------------------------------------------------------------ submission
 */

/* the end of the stream: an empty secondary update, the TA terminate, VDM
 * terminate */
void
sgxws_trace_vdm(struct sgxws_ctx *c)
{
   if (!SGX_ENV("SGX535_TRACE"))
      return;
   for (uint32_t va = c->vdm_start; va < c->vdm.bo.va + c->vdm.used; va += 4)
      fprintf(stderr, "vdm @%08x %08x\n", va, c->vdm.bo.map[(va - c->vdm.bo.va) / 4]);
}

void
sgxws_vdm_end(struct sgxws_ctx *c)
{
   /* its real data rows (3 with the SGX535's interleaved data store: 1 lost
    * the clear and every draw, sgxgen's stream has 3) */
   vdm_state(c, SGX_VDMCTRL_BLOCK_TYPE_PDS_STATE, c->empty_state,
             c->empty_state_rows, SGX_VDMCTRL_STATE_KIND_DMA, 0, 0);
   /* the TA terminate's 2 attributes */
   /* the target's own terminate region (terminate_prog), last x tile high,
    * last y tile low on both cores (the SGX535's the other way round: the TA
    * bins only a min(xt, yt) square of tiles [HW]); the same program frame
    * after frame comes back from pds_emit's memo */
   uint32_t term =
      c->dev->core->forms == SGX_FORMS_535 && c->rt
         ? terminate_prog(c, (c->rt->n.xt - 1) << 16 | (c->rt->n.yt - 1))
      : c->rt ? terminate_prog(c, (c->rt->n.xt - 1) << 16 |
                                     (DIV_ROUND_UP(c->rt->h, 32) - 1))
              : c->terminate;
   vdm_state(c, SGX_VDMCTRL_BLOCK_TYPE_PDS_STATE_TERMINATE, term, 3,
             SGX_VDMCTRL_STATE_KIND_TA_BLOCK, 2, 0);
   sgx_pack(vdm_slot(c), VDMCTRL_STREAM_TERMINATE0, t)
   {
   }
}

void
sgxws_use_bo(struct sgxws_ctx *c, const struct sgxws_bo *bo, bool write)
{
   for (unsigned i = 0; i < c->n_use; i++) {
      if (c->use[i].bo == bo) {
         c->use[i].write |= write;
         return;
      }
   }
   /* (the caller made room: sgxws_use_bo_room) */
   assert(c->n_use < ARRAY_SIZE(c->use));
   if (c->n_use < ARRAY_SIZE(c->use))
      c->use[c->n_use++] = (__typeof__(c->use[0])){bo, write};
}

bool
sgxws_use_bo_room(const struct sgxws_ctx *c, const struct sgxws_bo *const *bos,
                  unsigned n)
{
   unsigned more = 0;

   for (unsigned k = 0; k < n; k++) {
      bool listed = false;

      for (unsigned i = 0; i < c->n_use && !listed; i++)
         listed = c->use[i].bo == bos[k];
      for (unsigned j = 0; j < k && !listed; j++)
         listed = bos[j] == bos[k];
      more += !listed;
   }
   return c->n_use + more <= ARRAY_SIZE(c->use);
}

uint64_t
sgxws_now_ns(void)
{
   struct timespec ts;

   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* wait for the kick that last used ring slot i */
static int
slot_wait(struct sgxws_ctx *c, unsigned i, unsigned ms)
{
   uint32_t seq = c->slot_kick[i].seq;

   bool timed = ms && c->slot_kick[i].kicked_ns;

   if (!sgxws_seq_after(seq, c->done_seq))
      return 0;
   /* Render latency times only the renders a wait sees end: one already
    * done when first looked at ended at some point since its kick that
    * isn't known (a compositor idle between frames looks seconds later). */
   if (c->dev->kif->wait_seq(c, seq, timed ? 0 : ms)) {
      uint64_t ns;

      if (!timed || c->dev->kif->wait_seq(c, seq, ms))
         return -ETIMEDOUT;
      ns = sgxws_now_ns() - c->slot_kick[i].kicked_ns;
      c->ns_latency += ns;
      c->n_latency++;
      if (c->slot_kick[i].scanout) {
         c->ns_latency_scanout += ns;
         c->n_latency_scanout++;
      }
   }
   /* renders finish in kick order */
   c->done_seq = seq;
   return 0;
}

uint32_t
sgxws_done_seq(struct sgxws_ctx *c)
{
   /* oldest first: each one done moves done_seq on */
   for (unsigned n = 1; n <= c->slots; n++) {
      unsigned i = (c->slot + n) % c->slots;

      if (slot_wait(c, i, 0))
         break;
   }
   return c->done_seq;
}

static int sgxws_wait_seq_(struct sgxws_ctx *c, uint32_t seq,
                           unsigned timeout_ms);

int
sgxws_wait_seq(struct sgxws_ctx *c, uint32_t seq, unsigned timeout_ms)
{
   uint64_t t0 = sgxws_now_ns();
   int e = sgxws_wait_seq_(c, seq, timeout_ms);

   c->ns_fence_wait += sgxws_now_ns() - t0;
   return e;
}

static int
sgxws_wait_seq_(struct sgxws_ctx *c, uint32_t seq, unsigned timeout_ms)
{
   /* the kicks still in the slots, up to seq; the older ones were waited
    * for when their slot was used again */
   for (unsigned n = 1; n <= c->slots; n++) {
      unsigned i = (c->slot + n) % c->slots;

      if (!sgxws_seq_after(c->slot_kick[i].seq, seq) &&
          slot_wait(c, i, timeout_ms))
         return -ETIMEDOUT;
   }
   return 0;
}

int
sgxws_wait_idle(struct sgxws_ctx *c, unsigned timeout_ms)
{
   return sgxws_wait_seq_(c, c->kicks, timeout_ms);
}

/* code written since the last kick, to the GPU */
static int
ring_sync(struct sgxws_ctx *c, struct sgxws_ring *r)
{
   uint32_t end = (r->used + 7) & ~7u;
   int e;

   if (end <= r->uploaded)
      return 0;
   if ((e = c->dev->kif->code_upload(c->dev, &r->bo, r->uploaded,
                                     end - r->uploaded)))
      return e;
   r->uploaded = end;
   return 0;
}

static int
code_sync(struct sgxws_ctx *c)
{
   int e;

   if (!c->dev->kif->code_upload)
      return 0;
   if ((e = ring_sync(c, &c->eot_pool[0])) ||
       (e = ring_sync(c, &c->eot_pool[1])))
      return e;
   for (unsigned v = 0; v < 2; v++) {
      for (unsigned i = 0; i < c->usse[v].n; i++) {
         if ((e = ring_sync(c, &c->usse[v].chunk[i]->r)))
            return e;
      }
   }
   return 0;
}

/*
 * Submitting a frame doesn't wait for its render: the next frame records into
 * the next ring slot meanwhile, so the CPU's next frame overlaps the GPU's
 * last.  What the CPU must not touch while a render runs:
 *  - the ring slot it was recorded in, until it is done (the slot is used
 *    again c->slots submissions later);
 *  - under services, its render target's structures (render details, region
 *    headers, sync lists): the next frame into the same target is kicked
 *    once the one before is done, so a target has one render in flight.
 * Different targets (the back buffer, then the swap's copy to fb0) are in
 * flight together; the microkernel runs them in order.
 */
static int sgxws_flush_(struct sgxws_ctx *c, unsigned timeout_ms);

/* under services, the target's last render is done before its next scene's
 * first kick (the client writes its render details) */
static void
target_wait(struct sgxws_ctx *c)
{
   struct sgxws_rt *s = c->rt;
   uint64_t t0 = sgxws_now_ns();

   if (!c->dev->kif->rt_one_in_flight || c->ta_kicks)
      return;
   if (sgxws_seq_after(s->seq, c->done_seq) &&
       c->slot_kick[s->seq_slot].seq == s->seq &&
       slot_wait(c, s->seq_slot, 2000))
      mesa_loge("sgx: the target's last render did not finish");
   c->ns_target_wait += sgxws_now_ns() - t0;
}

/* a TA kick of what is recorded, the scene going on: the next objects start
 * a new VDM segment after this one's terminate */
static int
kick_ta(struct sgxws_ctx *c)
{
   const struct sgxws_kif *kif = c->dev->kif;
   int e;

   c->seg_draws = 0;
   /* the frame's kicks that fit in the backend's command ring with c->slots
    * frames in flight (the last is the frame's own kick) */
   if (kif->ring_kicks && c->ta_kicks + 2 > kif->ring_kicks / c->slots)
      return 0;
   target_wait(c);
   sgxws_vdm_end(c);
   if ((e = code_sync(c)) || (e = kif->kick_ta(c)))
      return e;
   c->ta_kicks++;
   c->last_blk_n = 0; /* the next kick's MTE starts without state */
   c->vdm.used = (c->vdm.used + 3) & ~3u;
   c->vdm_start = c->vdm.bo.va + c->vdm.used;
   return 0;
}

int
sgxws_flush(struct sgxws_ctx *c, unsigned timeout_ms)
{
   uint64_t t0 = sgxws_now_ns();
   int e = sgxws_flush_(c, timeout_ms);

   c->ns_flush += sgxws_now_ns() - t0;
   return e;
}

static int
sgxws_flush_(struct sgxws_ctx *c, unsigned timeout_ms)
{
   const struct sgxws_kif *kif = c->dev->kif;
   struct sgxws_rt *s = c->rt;
   uint32_t seq = c->kicks + 1;
   int e;

   if (!s)
      return 0;

   sgxws_vdm_end(c);
   target_wait(c);
   if ((e = code_sync(c)))
      mesa_loge("sgx: shader upload refused: %d", e);
   else
      e = kif->kick(c, seq);
   c->kicks = seq;
   c->slot_kick[c->slot].seq = seq;
   c->slot_kick[c->slot].kicked_ns = sgxws_now_ns();
   c->slot_kick[c->slot].scanout = c->target.scanout;
   s->seq = seq;
   s->seq_slot = c->slot;
   if (!e && timeout_ms) {
      uint64_t t0 = sgxws_now_ns();

      e = slot_wait(c, s->seq_slot, timeout_ms);
      c->ns_sync_wait += sgxws_now_ns() - t0;
   }
   if (!e && c->dev->frame_gap_us) {
      struct timespec ts = {0, (long)c->dev->frame_gap_us * 1000};

      nanosleep(&ts, NULL);
   }
   if (c->dev->verbose || e) {
      char info[96] = "";

      if (kif->frame_info)
         kif->frame_info(c, info, sizeof(info));
      mesa_logi(
         "sgx: frame %u (target %#x %ux%u frame %u, kick %u, slot %u, %.3f s): "
         "%u objects, %s, rc %d",
         c->frames, (unsigned)c->target.va, s->w, s->h, s->frames, seq, c->slot,
         sgxws_now_ns() / 1e9, c->draws, info, e);
   }

   s->frames++;
   c->frames++;
   c->rt = NULL;
   /* the next frame records into the next slot, once the render there is done */
   c->slot = (c->slot + 1) % c->slots;
   {
      uint64_t t0 = sgxws_now_ns(), dt;
      uint32_t waited = c->slot_kick[c->slot].seq, done = c->done_seq;

      if (slot_wait(c, c->slot, 2000) && !e)
         e = -ETIMEDOUT;
      dt = sgxws_now_ns() - t0;
      c->ns_slot_wait += dt;
      if (c->dev->verbose && dt > 2000000)
         mesa_logi(
            "sgx: slot %u: waited %.1f ms for kick %u (last kick %u, done "
            "%u)",
            c->slot, dt / 1e6, waited, c->kicks, done);
   }
   ring_use_slot(&c->pds_pix, c->slot);
   ring_use_slot(&c->pds_vtx, c->slot);
   /* (perf: what the frames before left in the rings is gone; sgxws_begin
    * empties these too) */
   c->last_vsec_va = 0;
   c->n_stc = c->stc_next = 0;
   c->n_fsc = c->fsc_next = 0;
   ring_use_slot(&c->gen, c->slot);
   ring_use_slot(&c->vdm, c->slot);
   return e;
}

/* ------------------------------------------------------------------ built-in
 * shaders */

void
sgxws_prog_builtin(struct sgxws_ctx *c, enum sgxws_builtin which,
                   struct sgxws_prog *s)
{
   memset(s, 0, sizeof(*s));
   switch (which) {
   case SGXWS_VS_XY:
   case SGXWS_VS_XYZ:
      s->vertex = true;
      s->code = usse_load(
         c, which == SGXWS_VS_XY ? &c->fixed.vs_xy : &c->fixed.vs_xyz, true);
      s->in_dwords = 4;
      s->out_dwords = 4;
      s->attr_dwords = which == SGXWS_VS_XY ? 2 : 3;
      break;
   case SGXWS_FS_UNIFORM:
      s->sec = usse_load(c, &c->fixed.fs_uniform_sec, false);
      s->code = usse_load(c, &c->fixed.fs_uniform, false);
      s->sec_dwords = SGXWS_FS_UNIFORM_DWORDS;
      s->uniform535 = c->dev->core->forms == SGX_FORMS_535;
      break;
   }
}

/* ------------------------------------------------------------------ compiled
 * programs */

#define PHAS_HI    0xfa440000u /* phas.i #pc, #temps/4 [wait] (docs/ISA.md) */
#define NOP_END_LO 0x00000000u
#define NOP_END_HI 0xf8040140u /* nop [end] */

static void
put(uint32_t *w, unsigned *n, uint32_t lo, uint32_t hi)
{
   w[2 * *n] = lo;
   w[2 * *n + 1] = hi;
   (*n)++;
}

static void
put_code(uint32_t *w, unsigned *n, const uint64_t *code, unsigned count)
{
   for (unsigned i = 0; i < count; i++)
      put(w, n, (uint32_t)code[i], (uint32_t)(code[i] >> 32));
}

uint32_t
sgxws_upload_vs(struct sgxws_ctx *c, const uint64_t *code, unsigned count,
                unsigned temps)
{
   /* fixed.vs_xy: [0] phas.i @p1, [1-4] the prologue, [7] phas.i @p2 [wait=2],
    * [9] emit.t3 r0, #0, #0 [end f12 f10], [10-11] the epilogue phase */
   const uint32_t *t = c->fixed.vs_xy.w;
   uint32_t *w = malloc((count + 12) * 8), va;
   uint8_t reloc[2];
   unsigned n = 0, p1, p2;

   if (!w)
      return 0;
   if (c->dev->core->forms == SGX_FORMS_535) {
      /* no phases: the code, then Apple's vertex end emit.t1 r0, #0, #0
       * [end f12 f3_20] (fixed vs535 programs; temporaries in the DOUTU) */
      /* SGX535_VSPROG=HI:LO,...: these instead of the program (bring-up
       * probes; the vertex end is still appended) */
      const char *vp = SGX_ENV("SGX535_VSPROG");
      if (vp && strchr(vp, ':')) {
         uint32_t *w2 = realloc(w, (32 + 2) * 8);
         if (w2)
            w = w2;
         while (vp && strchr(vp, ':') && n < 32) {
            uint32_t hi = strtoul(vp, NULL, 16);
            put(w, &n, strtoul(strchr(vp, ':') + 1, NULL, 16), hi);
            vp = strchr(vp, ',');
            vp = vp ? vp + 1 : NULL;
         }
      } else {
         put_code(w, &n, code, count);
      }
      if (SGX_ENV("SGX535_VSDUMP")) {
         fprintf(stderr, "vs upload %u instrs, %u temps:", count, temps);
         for (unsigned k = 0; k < count; k++)
            fprintf(stderr, " %08x:%08x", (uint32_t)(code[k] >> 32), (uint32_t)code[k]);
         fprintf(stderr, "\n");
      }
      put(w, &n, 0xa0200000u, 0xfb275000u);
      va = sgxws_usse_upload(c, true, w, n, NULL, 0);
      free(w);
      return va;
   }
   p1 = 6;
   p2 = p1 + 1 + count + 1;
   put(w, &n, p1,
       PHAS_HI |
          ((temps + 3) / 4)); /* phase 0 -> phase 1 with its temporaries */
   for (unsigned i = 1; i <= 4; i++)
      put(w, &n, t[2 * i], t[2 * i + 1]);
   put(w, &n, NOP_END_LO, NOP_END_HI);
   put(w, &n, p2, t[2 * 7 + 1]); /* phase 1 -> the epilogue */
   put_code(w, &n, code, count);
   put(w, &n, t[2 * 9], t[2 * 9 + 1]);
   put(w, &n, t[2 * 10], t[2 * 10 + 1]);
   put(w, &n, t[2 * 11], t[2 * 11 + 1]);
   reloc[0] = 0;
   reloc[1] = p1;
   va = sgxws_usse_upload(c, true, w, n, reloc, 2);
   free(w);
   return va;
}

/* sop2's fields (hw10, docs/ISA.md "sop2"): c1 h6-8 (complement h24), c2
 * h3-5 (h15), a1 h20-21 (h11), a2 h9-10 (h2), cop l18-19, aop l16-17, end
 * h18, dst l21-27 (bank h0-1: o 1, pa 2); the base is
 * `sop2 r0, pa0, o0 [skipinv]` with every factor zero, add.  The alpha
 * selectors number zero, s1a, s2a. */
static uint32_t
alpha_sel(unsigned s)
{
   return (s & 7) == SGXWS_BS_S1A ? 1 : (s & 7) == SGXWS_BS_S2A ? 2 : 0;
}

/* end: the blend is the last instruction and writes o0; otherwise it
 * writes pa<c> back for the colour mask */
void
sgxws_blend_words(const struct sgxws_blend *b, unsigned color_pa, bool end,
                  uint32_t w[2])
{
   uint32_t hi = 0x80800000u;

   hi |= end ? 1u << 18 | 1 : 2;
   hi |= (b->c1 & 7u) << 6 | (b->c1 & SGXWS_BS_INV ? 1u << 24 : 0);
   hi |= (b->c2 & 7u) << 3 | (b->c2 & SGXWS_BS_INV ? 1u << 15 : 0);
   hi |= alpha_sel(b->a1) << 20 | (b->a1 & SGXWS_BS_INV ? 1u << 11 : 0);
   hi |= alpha_sel(b->a2) << 9 | (b->a2 & SGXWS_BS_INV ? 1u << 2 : 0);
   /* src1 l7-13 (bank l30-31), src2 l0-6 (bank l28-29): pa = 2, o = 1 */
   w[0] = (b->swap ? 0x60000000u | color_pa : 0x90000000u | color_pa << 7) |
          (end ? 0 : color_pa << 21) | (b->cop & 3u) << 18 |
          (b->aop & 3u) << 16;
   w[1] = hi;
}

/* A constant-colour blend (STATE.md "Constant-colour blending"):
 *    sopwm r1, Y, o0      [c1=zero c2=Fd]           dst * Fd, all four bytes
 *    sopwm r1, Y, o0      [mask=8 c1=zero c2=Fda]   the alpha byte: dst.a * Fda
 *    sopwm r0, pa<c>, X   [c1=Fs c2=zero]           src * Fs
 *    sopwm r0, pa<c>, X   [mask=8 c1=Fsa c2=zero]   src.a * Fsa
 *    sop2  o0, r0, r1     [end c1=one c2=one cop a1=one a2=one aop]
 * X and Y are the colour, the tile or the constant, whichever the factor
 * reads.  With end false the sop2 writes pa<c> back for the colour mask; with
 * swap it reads r1, r0 (a reverse subtract).  With atrade the two alpha
 * products go to the other register (r0.a = dst.a * Fda, r1.a = src.a * Fsa),
 * after both whole-colour ones, so alpha subtracts the other way round. */
/* A GL blend factor as one sopwm factor select (ISA.md "sopwm": 0 zero,
 * 1 asat, 2 s1, 3 s1a, 6 s2, 7 s2a, and a complement bit) and the operand the
 * instruction reads for it.  The dst-side product is src1 * 0 + o0 * Fd: src1 is
 * the operand the factor reads, src2 (o0) the tile.  The src-side product is
 * pa<c> * Fs + src2 * 0: src1 is the source colour, src2 the operand the factor
 * reads.  So the source colour is s1 on both sides, the tile s2 on both, and
 * the constant s1 on the dst side and s2 on the src side. */
enum blend_reads { BLEND_READS_COLOUR, BLEND_READS_TILE, BLEND_READS_CONSTANT };

struct blend_factor_sel {
   enum blend_reads reads;
   unsigned sel;
   bool inv;
};

static struct blend_factor_sel
blend_factor_sel(unsigned factor, bool dst_side)
{
   enum { ZERO = 0, ASAT = 1, S1 = 2, S1A = 3, S2 = 6, S2A = 7 };
   const unsigned k = dst_side ? S1 : S2, ka = dst_side ? S1A : S2A;
   bool inv = factor == SGXWS_BF_ONE || factor == SGXWS_BF_ONE_MINUS_SRC_COLOR ||
              factor == SGXWS_BF_ONE_MINUS_SRC_ALPHA ||
              factor == SGXWS_BF_ONE_MINUS_DST_COLOR ||
              factor == SGXWS_BF_ONE_MINUS_DST_ALPHA ||
              factor == SGXWS_BF_ONE_MINUS_CONSTANT_COLOR ||
              factor == SGXWS_BF_ONE_MINUS_CONSTANT_ALPHA;

   switch (factor) {
   case SGXWS_BF_SRC_COLOR:
   case SGXWS_BF_ONE_MINUS_SRC_COLOR:
      return (struct blend_factor_sel){BLEND_READS_COLOUR, S1, inv};
   case SGXWS_BF_SRC_ALPHA:
   case SGXWS_BF_ONE_MINUS_SRC_ALPHA:
      return (struct blend_factor_sel){BLEND_READS_COLOUR, S1A, inv};
   case SGXWS_BF_DST_COLOR:
   case SGXWS_BF_ONE_MINUS_DST_COLOR:
      return (struct blend_factor_sel){BLEND_READS_TILE, S2, inv};
   case SGXWS_BF_DST_ALPHA:
   case SGXWS_BF_ONE_MINUS_DST_ALPHA:
      return (struct blend_factor_sel){BLEND_READS_TILE, S2A, inv};
   case SGXWS_BF_SRC_ALPHA_SATURATE:
      /* min(src1.a, 1 - src2.a) = min(As, 1 - Ad) on the src side, the only
       * side GLES allows it on */
      return (struct blend_factor_sel){BLEND_READS_TILE, ASAT, false};
   case SGXWS_BF_CONSTANT_COLOR:
   case SGXWS_BF_ONE_MINUS_CONSTANT_COLOR:
      return (struct blend_factor_sel){BLEND_READS_CONSTANT, k, inv};
   case SGXWS_BF_CONSTANT_ALPHA:
   case SGXWS_BF_ONE_MINUS_CONSTANT_ALPHA:
      return (struct blend_factor_sel){BLEND_READS_CONSTANT, ka, inv};
   default: /* ZERO, and ONE as its complement */
      return (struct blend_factor_sel){BLEND_READS_COLOUR, ZERO, inv};
   }
}

#define BLEND_CONST_INSTS 5

static void
blend_const_words(const struct sgxws_blend *b, unsigned color_pa, bool end,
                  uint32_t w[BLEND_CONST_INSTS][2])
{
   const unsigned f[4] = {b->fd, b->fda, b->fs, b->fsa};

   for (unsigned i = 0; i < 4; i++) {
      struct blend_factor_sel fs = blend_factor_sel(f[i] < 15 ? f[i] : 0, i < 2);
      uint32_t lo, hi;

      if (i < 2) { /* src1 at l7-13, bank l30-31: pa 2, o 1, sa 3 */
         lo = fs.reads == BLEND_READS_COLOUR ? 0x80000000u | color_pa << 7
              : fs.reads == BLEND_READS_TILE ? 0x40000000u
                                             : 0xc0000000u | SGXWS_BLEND_CONST_SA << 7;
         lo |= 0x10200000; /* r1, src2 o0 */
         /* the factor is c2: h3-5, complement h15 */
         hi = fs.sel << 3 | (fs.inv ? 1u << 15 : 0) | (i ? 0x90800800 : 0x90807800);
      } else { /* src2 at l0-6, bank l28-29: pa 2, o 1, sa 3 */
         lo = fs.reads == BLEND_READS_COLOUR ? 0x20000000u | color_pa
              : fs.reads == BLEND_READS_TILE ? 0x10000000u
                                             : 0x30000000u | SGXWS_BLEND_CONST_SA;
         lo |= color_pa << 7 | 0x80000000; /* r0, src1 pa<c> */
         /* the factor is c1: h6-8, complement h24 */
         hi = fs.sel << 6 | (fs.inv ? 1u << 24 : 0) | (i == 3 ? 0x90800800 : 0x90807800);
      }
      if (b->atrade && (i & 1))
         lo ^= 1u << 21; /* r1 <-> r0 */
      w[i][0] = lo;
      w[i][1] = hi;
   }
   if (b->atrade) {
      /* dst*Fd, src*Fs, then the alphas: neither alpha may be overwritten */
      uint32_t t[2] = {w[1][0], w[1][1]};

      w[1][0] = w[2][0], w[1][1] = w[2][1];
      w[2][0] = t[0], w[2][1] = t[1];
   }
   /* cop l18-19, aop l16-17; without end pa<c> (dst bank h1, number l21-27) */
   w[4][0] = (b->swap ? 1u << 7 : 1u) | (b->cop & 3u) << 18 |
             (b->aop & 3u) << 16 | (end ? 0 : color_pa << 21);
   w[4][1] = 0x81808804 | (end ? 1u << 18 | 1 : 2);
}

/* the blend's instructions; keep_going drops the end bit of one that would end
 * the program */
static void
put_blend(uint32_t *w, unsigned *n, const struct sgxws_blend *b,
          unsigned color_pa, bool end, bool keep_going)
{
   if (b->constant) {
      uint32_t k[BLEND_CONST_INSTS][2];

      blend_const_words(b, color_pa, end, k);
      for (unsigned i = 0; i < BLEND_CONST_INSTS; i++)
         put(w, n, k[i][0],
             i == BLEND_CONST_INSTS - 1 && keep_going ? k[i][1] & ~(1u << 18)
                                                      : k[i][1]);
   } else {
      uint32_t k[2];

      sgxws_blend_words(b, color_pa, end, k);
      put(w, n, k[0], keep_going ? k[1] & ~(1u << 18) : k[1]);
   }
}

/* sopwm o0, pa<c>, pa<c> [skipinv end mask=m c1=zero c2=zero cop=max aop=max]
 * (hw12): the mask's x y z w are h12 h13 h14 h11 */
static void
wmask_words(unsigned m, unsigned color_pa, uint32_t w[2])
{
   w[0] = 0xa0000000u | color_pa << 7 | color_pa;
   w[1] = 0x90b40601u | (m & 1 ? 1u << 12 : 0) | (m & 2 ? 1u << 13 : 0) |
          (m & 4 ? 1u << 14 : 0) | (m & 8 ? 1u << 11 : 0);
}

static uint32_t
upload_fs(struct sgxws_ctx *c, const uint64_t *code, unsigned count,
          const uint64_t *code1, unsigned count1, unsigned color_pa,
          const struct sgxws_blend *blend, const struct sgxws_fs_feedback *fb,
          unsigned temps);

uint32_t
sgxws_upload_fs(struct sgxws_ctx *c, const uint64_t *code, unsigned count,
                unsigned color_pa, const struct sgxws_blend *blend,
                const struct sgxws_fs_feedback *fb, unsigned temps)
{
   return upload_fs(c, code, count, NULL, 0, color_pa, blend, fb, temps);
}

uint32_t
sgxws_upload_fs_split(struct sgxws_ctx *c, const uint64_t *code, unsigned n,
                      const uint64_t *code1, unsigned n1, unsigned color_pa1,
                      const struct sgxws_blend *blend,
                      const struct sgxws_fs_feedback *fb, unsigned temps)
{
   return upload_fs(c, code, n, code1, n1, color_pa1, blend, fb, temps);
}

/* st.a.d sa<SGXWS_VISIBLE_SA>, #0, #1 [skipinv]: a store at sa6 + 4, from
 * the pixels the program runs for, not the 2x2 quads' helpers */
static_assert(SGXWS_VISIBLE_SA == 6, "the store's encoding");
#define ST_VISIBLE_LO 0xa0018001u
#define ST_VISIBLE_HI 0xf0870004u

static uint32_t
upload_fs(struct sgxws_ctx *c, const uint64_t *code, unsigned count,
          const uint64_t *code1, unsigned count1, unsigned color_pa,
          const struct sgxws_blend *blend, const struct sgxws_fs_feedback *fb,
          unsigned temps)
{
   int discard_pa = fb ? fb->discard_pa : -1, depth_pa = fb ? fb->depth_pa : -1;
   /* the plane pcoeff reads: on a 4x target after the sample positions */
   int plane_pa = discard_pa + (fb && fb->ms4 ? 1 : 0);
   uint32_t *w = malloc((count + count1 + 13) * 8), va, b[2];
   bool masked = blend && blend->wmask != 0xf;
   bool visible = blend && blend->visible;
   unsigned n = 0;

   if (!w)
      return 0;
   /* a constant-colour blend works in r0, r1 */
   if (blend && blend->blend && blend->constant && temps < 2)
      temps = 2;
   /* SGX535 discard: ONE phase, as Apple's (iOS capture capall2/discard,
    * r_0018b000 +0x5d8): pcoeff pa0, pa2, sa8; the test; (p1) atst8 pa4,
    * p0.nw, pa4, sa5, sa7 [end sel34]; then the colour and mov o0 [end]
    * (atst8's [end] ends the feedback, not the program). Ours keeps the 545's
    * secondaries (sa3, sa4: sgx_draw.c) and the compiler's colour before the
    * feedback nop. pcoeff: Apple's first field 0 with the plane at pa1 (the
    * 545's form has the plane there); SGX535_PCOEFF=a,b overrides the fields.
    * TODO gl_FragDepth (depthf) on the 535. */
   if (discard_pa >= 0 && depth_pa < 0 && c->dev->core->forms == SGX_FORMS_535 &&
       !code1 && count && !SGX_ENV("SGX535_FSPROG")) {
      unsigned pa_a = 0, pa_b = plane_pa + 1;
      const char *pc = SGX_ENV("SGX535_PCOEFF");

      if (pc && strchr(pc, ','))
         pa_a = strtoul(pc, NULL, 0), pa_b = strtoul(strchr(pc, ',') + 1, NULL, 0);
      /* src2 = sa8 = the ISPA word (Apple's secondaries: sa5 0xe00f, sa7
       * 0xee00, sa8 0x09d00300 = its ISPA; ours sa3/sa4 + sa8, sgx_draw.c) */
      put(w, &n, 0xb0000000u | (pa_a & 0x7f) << 14 | (pa_b & 0x7f) << 7 |
                    ((uint32_t)SGX_OPT_NUM("SGX535_PCOEFF_SA", 8) & 0x7f),
          0xf8300004u); /* pcoeff pa<a>, pa<b>, sa8 */
      if (visible)
         put(w, &n, ST_VISIBLE_LO, ST_VISIBLE_HI);
      put_code(w, &n, code, count - 1); /* without the feedback nop */
      /* (p1) atst8 pa<c>, p0.nw, pa<c>, sa3, sa<src2>: src2 = sa7 (pair sa7
       * 0xee00 / sa8 ISPA, Apple's); SGX535_ATST_SRC2=4 = the 545's sa4 */
      /* dst/src0: a scratch register after the plane (Apple's pa4 past
       * v + plane), not the colour: atst8 writes its dst [HW] */
      unsigned scr = (unsigned)SGX_OPT_NUM("SGX535_ATST_REG", plane_pa + 3);
      put(w, &n, 0xf0000180u | (scr & 0x7f) << 21 | (scr & 0x7f) << 14 |
                    ((uint32_t)SGX_OPT_NUM("SGX535_ATST_SRC2", 7) & 0x7f),
          0xf9340406u | (SGX_OPT_BOOL("SGX535_NOSEL34", false) ? 0 : 0x20u));
      /* the rest runs as a second phase, from DOUTU w1's pc: on 16 bytes */
      if (n & 1)
         put(w, &n, 0, 0xf8000140u); /* nop */
      unsigned pc1 = n;
      if (blend && blend->blend)
         put_blend(w, &n, blend, color_pa, !masked, false);
      if (masked) {
         wmask_words(blend->wmask, color_pa, b);
         put(w, &n, b[0], b[1]);
      } else if (!blend || !blend->blend) {
         put(w, &n, 0xa0000000u | color_pa << 7, 0x28851001u); /* mov o0, pa<c> [end mask=1] */
      }
      if (SGX_ENV("SGX_DUMP_USSE"))
         for (unsigned k = 0; k < n; k++)
            fprintf(stderr, "USSE %08x %08x\n", w[2 * k], w[2 * k + 1]);
      va = sgxws_usse_upload(c, false, w, n, NULL, 0);
      if (va) {
         unsigned slot = c->disc535_n++ % ARRAY_SIZE(c->disc535_va);

         c->disc535_va[slot] = va;
         c->disc535_pc[slot] = (usse_heap_off(c, va, false) & USSE_WINDOW_MASK) / 8 + pc1;
      }
      free(w);
      return va;
   }
   if ((discard_pa >= 0 || depth_pa >= 0) &&
       c->dev->core->forms != SGX_FORMS_535) {
      /*
       * A program that discards runs in two phases (ISA.md "Phases, visibility
       * feedback and discard"):
       * phase 0 = phas to phase 1, pcoeff (hands the ISP the depth plane
       * the PDS iterated into pa<n>..), the shader with the keep predicate in
       * p1, and atst8 [end] in place of the compiler's feedback nop (its last
       * instruction); phase 1, on an even instruction, = the colour out
       * without end, then phas.i #0, #0 [end].
       * A gl_FragDepth write puts depthf pa<depth_pa>, sa3, sa4 [end] there
       * instead ((p1) depthf with a discard), and without a discard a no-op
       * in pcoeff's slot (sgxws_fs_feedback).
       */
      uint8_t reloc[1] = {0};

      put(w, &n, 0,
          0xfa440100u | ((temps + 3) / 4)); /* phas.i #phase1, #t [wait=1] */
      if (discard_pa >= 0)
         put(w, &n,
             0xb0000004u | (uint32_t)plane_pa << 14 |
                (uint32_t)(plane_pa + 1) << 7,
             0xf8300004u); /* pcoeff pa<n>, pa<n+1>, sa4 */
      else
         put(w, &n, 0xa0000000u, 0x28a10002u); /* mov pa0, pa0 [skipinv rcnt] */
      put_code(w, &n, code, count - 1);
      if (depth_pa >= 0)
         /* (p1) depthf pa<d>, sa3, sa4 [end]: h9-10 = 2 (p1) with a discard,
          * 0 (every pixel) without (ISA.md, gl_FragDepth, H10) */
         put(w, &n, 0xf0000184u | (uint32_t)depth_pa << 14,
             discard_pa >= 0 ? 0xfb340404u : 0xfb340004u);
      else
         put(w, &n, 0xf0000184u | color_pa << 21 | color_pa << 14,
             0xf9340406u); /* atst8 [end] */
      if (n & 1)
         put(w, &n, 0, 0xf8000140u); /* nop: phase 1 on 16 bytes */
      w[0] = n;                      /* relocated to an absolute pc */
      if (visible)
         put(w, &n, ST_VISIBLE_LO, ST_VISIBLE_HI);
      /* split: the colour's code runs here, only for the pixels that pass */
      if (code1)
         put_code(w, &n, code1, count1);
      if (blend && blend->blend)
         put_blend(w, &n, blend, color_pa, !masked, true); /* without end */
      if (masked) {
         wmask_words(blend->wmask, color_pa, b);
         put(w, &n, b[0], b[1] & ~(1u << 18));
      } else if (!blend || !blend->blend) {
         put(w, &n, 0xa0000000u | color_pa << 7,
             0x28a10001u); /* mov o0, pa<c> [skipinv rcnt] */
      }
      put(w, &n, 0, 0xfa4c0700u); /* phas.i #0, #0 [end wait=7] */
      va = sgxws_usse_upload(c, false, w, n, reloc, 1);
      free(w);
      return va;
   }
   /* SGX535_FSPROG=HI:LO,...: the whole program instead (bring-up probes;
    * the last one carries [end]) */
   const char *fp = c->dev->core->forms == SGX_FORMS_535 ? SGX_ENV("SGX535_FSPROG") : NULL;
   if (fp && strchr(fp, ':')) {
      uint32_t *w2 = realloc(w, 34 * 8);
      if (w2)
         w = w2;
      while (fp && strchr(fp, ':') && n < 32) {
         uint32_t hi = strtoul(fp, NULL, 16);
         put(w, &n, strtoul(strchr(fp, ':') + 1, NULL, 16), hi);
         fp = strchr(fp, ',');
         fp = fp ? fp + 1 : NULL;
      }
      va = sgxws_usse_upload(c, false, w, n, NULL, 0);
      free(w);
      return va;
   }
   /* the SGX535 has no phases (no phas.i prologue) */
   if (c->dev->core->forms != SGX_FORMS_535)
      put(w, &n, 0, PHAS_HI | 0x700); /* phas.i #0, #0 [wait=7] */
   if (visible)
      put(w, &n, ST_VISIBLE_LO, ST_VISIBLE_HI);
   put_code(w, &n, code, count);
   if (blend && blend->blend)
      put_blend(w, &n, blend, color_pa, !masked, false);
   /* limm o0, #0xff000000 (clear535_code's, without its end) */
   if (blend && blend->alpha1)
      put(w, &n, 0xff000000u & 0x1fffff,
          0xfca00000u | ((0xff000000u >> 21) & 0x1f) << 4 |
             (0xff000000u >> 26) << 12 | 1);
   if (masked) {
      wmask_words(blend->wmask, color_pa, b);
      put(w, &n, b[0], b[1]);
   } else if (!blend || !blend->blend) {
      /* SGX535: a closing run of pck writing pa<c> (every byte between
       * them) writes o0 instead, the last one [end], as Apple's programs do
       * (pck.u8.f16 o0, ... [end]); the pck pair into pa<c> then mov o0
       * left a dither-like plaid on every varying [HW] */
      unsigned run = 0, bytes = 0;

      if (c->dev->core->forms == SGX_FORMS_535) {
         for (unsigned k = n; k > 0; k--) {
            uint32_t lo = w[2 * (k - 1)], hi = w[2 * (k - 1) + 1];

            if (hi >> 27 != 8 || (hi & 3) != 2 || (lo >> 21 & 0x7f) != color_pa)
               break;
            bytes |= hi >> 2 & 0xf;
            run++;
         }
      }
      if (run && bytes == 0xf) {
         for (unsigned k = n - run; k < n; k++) {
            w[2 * k] &= ~(0x7fu << 21);         /* register 0 */
            w[2 * k + 1] = (w[2 * k + 1] & ~3u) | 1; /* bank o */
         }
         w[2 * (n - 1) + 1] |= 1u << 18; /* end */
      } else {
         /* mov o0, pa<c> [skipinv end mask=1]; without the mask this mov
          * locks the GPU up */
         put(w, &n, 0xa0000000u | color_pa << 7, 0x28851001u);
      }
   }
   if (SGX_ENV("SGX_DUMP_USSE")) /* bring-up: the fragment program, "lo hi" (sgx-disasm -x) */
      for (unsigned k = 0; k < n; k++)
         fprintf(stderr, "USSE %08x %08x\n", w[2 * k], w[2 * k + 1]);
   va = sgxws_usse_upload(c, false, w, n, NULL, 0);
   free(w);
   return va;
}

uint32_t
sgxws_upload_fs_secondary(struct sgxws_ctx *c, const uint64_t *code,
                          unsigned count)
{
   uint32_t *w = malloc((count + 2) * 8), va;
   unsigned n = 0;

   if (!w)
      return 0;
   if (c->dev->core->forms != SGX_FORMS_535)
      put(w, &n, 0, PHAS_HI | 0x700);
   put_code(w, &n, code, count);
   put(w, &n, NOP_END_LO, NOP_END_HI);
   va = sgxws_usse_upload(c, false, w, n, NULL, 0);
   free(w);
   return va;
}

/* The clear's pixel program with a colour mask (wmask: bytes of the packed
 * BGRA8, as sgxws_blend's): the iterated colour through the colour mask's
 * sopwm instead of copy_fs's mov. */
static uint32_t
clear_pds_masked(struct sgxws_ctx *c, unsigned wmask)
{
   if (!c->clear_pds_masked[wmask]) {
      uint32_t w[4], fs;

      w[0] = 0;
      w[1] = PHAS_HI | 0x700; /* phas.i #0, #0 [wait=7] */
      wmask_words(wmask, 0, w + 2);
      fs = sgxws_usse_upload(c, false, w, 2, NULL, 0);
      c->clear_pds_masked[wmask] =
         pds_pixel(c, doutu_w0(c, fs, false, 0), doutu_w1_pixel(true, false),
                   &clear_douti, NULL, NULL, NULL, 1, NULL, NULL);
   }
   return c->clear_pds_masked[wmask];
}

uint32_t
sgxws_next_seq(const struct sgxws_ctx *c)
{
   return c->kicks + 1;
}

unsigned
sgxws_frame_objects(const struct sgxws_ctx *c)
{
   return c->draws;
}

void
sgxws_get_stats(struct sgxws_ctx *c, struct sgxws_stats *st, bool reset)
{
   st->ns_flush = c->ns_flush;
   st->ns_cmd = c->ns_cmd;
   st->ns_kick = c->ns_kick;
   st->ns_target_wait = c->ns_target_wait;
   st->ns_slot_wait = c->ns_slot_wait;
   st->ns_sync_wait = c->ns_sync_wait;
   st->ns_fence_wait = c->ns_fence_wait;
   st->ns_latency = c->ns_latency;
   st->ns_latency_scanout = c->ns_latency_scanout;
   st->n_latency = c->n_latency;
   st->n_latency_scanout = c->n_latency_scanout;
   st->room_flushes = c->room_flushes;
   st->gpu_indices = c->gpu_indices;
   st->gpu_verts = c->gpu_verts;
   st->state_sent = c->state_sent;
   st->state_skipped = c->state_skipped;
   st->perf_vsec_hits = c->perf_vsec_hits;
   st->perf_stc_hits = c->perf_stc_hits;
   st->perf_fsc_hits = c->perf_fsc_hits;
   st->bo_allocs = c->dev->bo_allocs;
   st->bo_cached = c->dev->bo_cached;
   st->bo_busy = c->dev->bo_busy;
   st->gem_live = c->dev->gem_live;
   st->gem_bytes = c->dev->gem_bytes;
   st->gem_made = c->dev->gem_made;
   st->gem_closed = c->dev->gem_closed;
   st->code_resets = c->dev->code_resets;
   st->zombies = c->dev->zombies;
   st->zombie_bytes = c->dev->zombie_bytes;
   st->cached = c->dev->cached;
   st->cached_bytes = c->dev->cached_bytes;
   if (reset) {
      c->dev->bo_allocs = c->dev->bo_cached = c->dev->bo_busy = 0;
      c->dev->gem_made = c->dev->gem_closed = c->dev->code_resets = 0;
      c->state_sent = c->state_skipped = 0;
      c->perf_vsec_hits = c->perf_stc_hits = c->perf_fsc_hits = 0;
      c->ns_flush = c->ns_cmd = c->ns_kick = c->ns_target_wait =
         c->ns_slot_wait = 0;
      c->ns_sync_wait = c->ns_fence_wait = c->ns_latency =
         c->ns_latency_scanout = 0;
      c->n_latency = c->n_latency_scanout = c->room_flushes = 0;
      c->gpu_indices = c->gpu_verts = 0;
   }
}
