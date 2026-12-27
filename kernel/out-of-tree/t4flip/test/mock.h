#pragma once
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32; typedef uint64_t u64; typedef int64_t s64; typedef uint32_t dma_addr_t; typedef s64 ktime_t;
#define __iomem
#define __init
#define __exit
#define THIS_MODULE 0
#define ERR_PTR(e) ((void *)(intptr_t)(e))
#define PTR_ERR(p) ((long)(intptr_t)(p))
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define swap(a, b) do { __typeof__(a) t_ = a; a = b; b = t_; } while (0)
#define _IOW(a, b, c) ((a) << 8 | (b))
#define NSEC_PER_MSEC 1000000LL
#define module_param(a, b, c)
#define module_init(f) int (*mod_init)(void) = f;
#define module_exit(f)
#define MODULE_LICENSE(x)
#define MODULE_IMPORT_NS(x)
#define MISC_DYNAMIC_MINOR 0
#define DMA_BIT_MASK(n) 0
#define pr_info(...)
struct device; struct inode; struct file;
struct file_operations { void *owner; long (*unlocked_ioctl)(struct file *, unsigned, unsigned long); int (*release)(struct inode *, struct file *); };
struct miscdevice { int minor; const char *name; const struct file_operations *fops; int mode; struct device *this_device; };
static int misc_register(struct miscdevice *m) { return 0; } static void misc_deregister(struct miscdevice *m) {}
#define dma_coerce_mask_and_coherent(a, b)
/* locks: check they are balanced and taken in order */
typedef struct { int held; } spinlock_t; struct mutex { int held; };
#define DEFINE_SPINLOCK(n) spinlock_t n
#define DEFINE_MUTEX(n) struct mutex n
#define spin_lock_irqsave(l, f) do { (void)(f = 0); assert(!(l)->held); (l)->held = 1; } while (0)
#define spin_unlock_irqrestore(l, f) do { assert((l)->held); (l)->held = 0; } while (0)
static void mutex_lock(struct mutex *m) { assert(!m->held); m->held = 1; } static void mutex_unlock(struct mutex *m) { assert(m->held); m->held = 0; }
/* fences */
struct dma_fence; struct dma_fence_cb; typedef void (*fcb)(struct dma_fence *, struct dma_fence_cb *);
struct dma_fence_cb { fcb func; struct dma_fence *on; }; struct dma_fence { int ref, done; struct dma_fence_cb *cb; };
extern int live_fences;
static void dma_fence_put(struct dma_fence *f) { if (f && !--f->ref) { assert(!f->cb); live_fences--; free(f); } }
static int dma_fence_add_callback(struct dma_fence *f, struct dma_fence_cb *c, fcb fn) { extern int early; if (early && rand() % 3 == 0) f->done = 1; if (f->done) return -ENOENT; assert(!f->cb); c->func = fn; c->on = f; f->cb = c; return 0; }
static bool dma_fence_remove_callback(struct dma_fence *f, struct dma_fence_cb *c) { bool r = f->cb == c; if (r) f->cb = 0; return r; }
static long dma_fence_wait(struct dma_fence *f, bool i) { f->done = 1; return 0; }
struct dma_resv { struct dma_fence *w; };
#define DMA_RESV_USAGE_WRITE 1
static int dma_resv_get_singleton(struct dma_resv *r, int u, struct dma_fence **o) { *o = r->w && !r->w->done ? r->w : 0; if (*o) (*o)->ref++; return 0; }
struct dma_buf { size_t size; struct dma_resv *resv; struct dma_resv rs; int ref, id, maps; }; struct dma_buf_attachment { struct dma_buf *b; };
struct scatterlist { int x; }; struct sg_table { int nents; struct scatterlist *sgl; };
extern struct dma_buf bufs[8]; extern u32 regs[64]; extern ktime_t now;
static struct dma_buf *dma_buf_get(int fd) { if (fd < 0) return ERR_PTR(-EBADF); bufs[fd].ref++; return &bufs[fd]; } static void dma_buf_put(struct dma_buf *b) { assert(b->ref > 0); b->ref--; }
#define DMA_TO_DEVICE 1
static struct dma_buf *mapping;
static struct dma_buf_attachment *dma_buf_attach(struct dma_buf *b, struct device *d) { struct dma_buf_attachment *a = malloc(sizeof *a); a->b = b; return a; }
static void dma_buf_detach(struct dma_buf *b, struct dma_buf_attachment *a) { free(a); }
static struct sg_table *dma_buf_map_attachment_unlocked(struct dma_buf_attachment *a, int d) { struct sg_table *t = malloc(sizeof *t); t->nents = 1; t->sgl = (void *)(uintptr_t)(0x1000 * (a->b->id + 1)); a->b->maps++; return t; }
static void dma_buf_unmap_attachment_unlocked(struct dma_buf_attachment *a, struct sg_table *t, int d) { a->b->maps--; free(t); }
#define sg_dma_len(s) (1u << 30)
#define sg_dma_address(s) ((dma_addr_t)(uintptr_t)(s))
static void writel(u32 v, void *p) { extern void wrote(int, u32); wrote((int)(((char *)p - (char *)regs)), v); } static u32 readl(void *p) { return 0xf00; }
static void *ioremap(u32 a, int n) { return regs; } static void iounmap(void *p) {}
static ktime_t ktime_get(void) { return now; }
#define ktime_sub(a, b) ((a) - (b))
#define ktime_to_ns(a) (a)
#define div_s64(a, b) ((a) / (b))
static void usleep_range(unsigned long a, unsigned long b) { now += (s64)b * 1000; }
#define msecs_to_jiffies(x) (x)
typedef int wait_queue_head_t;
#define DECLARE_WAIT_QUEUE_HEAD(n) wait_queue_head_t n
#define wake_up_all(q)
extern int gpu_step(void); extern int waits;
#define wait_event_interruptible_timeout(q, c, t) ({ long r_ = t; if (!(c)) { waits++; while (!(c)) if (!gpu_step()) { r_ = 0; break; } } r_; })
