// SPDX-License-Identifier: GPL-2.0
/*
 * t4flip: zero-copy scanout for the iPhone 4 (A4 CLCD). /dev/t4flip, ioctl T4FLIP_SHOW(dma-buf fd):
 * the buffer must be one physically contiguous block of at least a 640x960 XRGB8888 frame (a CMA
 * dma-heap buffer); the CLCD's base register (0x89004044) is pointed at it and latched (0x8900404c = 1),
 * as the boot script does for the iBEC framebuffer. Replaces simpledrm's 2.4 MB copy a frame (DIRTYFB:
 * 19.6 ms average, trace 2026-12-14). Up to 4 shown buffers stay mapped (reused, no per-flip cache clean); closing the device puts
 * the original framebuffer back.
 *
 * 2026-12-23, asynchronous flips: T4FLIP_QUEUE(fd) returns at once and shows the buffer when the GPU job that
 * writes it (the dma-buf's write fences) is done, from the fence's callback; SurfaceFlinger no longer sits in
 * glFinish. T4FLIP_RETIRE(fd) waits until a buffer is neither queued nor scanned, so it can be drawn into.
 * T4FLIP_SHOW of a buffer that is queued or shown does nothing (gralloc's post after a queue).
 */
#include <linux/delay.h>
#include <linux/dma-buf.h>
#include <linux/dma-fence.h>
#include <linux/dma-resv.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/scatterlist.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define CLCD_BASE	0x89004000
#define CLCD_FB		0x44
#define CLCD_LATCH	0x4c
#define FRAME_BYTES	(640 * 960 * 4)
#define T4FLIP_SHOW	_IOW('t', 1, int)
#define T4FLIP_QUEUE	_IOW('t', 2, int)
#define T4FLIP_RETIRE	_IOW('t', 3, int)
#define FRAME_NS	(17 * NSEC_PER_MSEC)	/* the latch waits for the next vertical blank */

struct shown {
	struct dma_buf *buf;
	struct dma_buf_attachment *att;
	struct sg_table *sgt;
	dma_addr_t addr;
	u64 used;
};

/*
 * 2026-12-15: mapped buffers are kept (SurfaceFlinger cycles through 2-3 framebuffers). Mapping an
 * attachment cleans the whole 2.4 MB frame from the CPU cache by MVA (v7_dma_clean_range): 35% of
 * SurfaceFlinger's CPU, ~8% of the phone's, for a buffer only the GPU wrote. A cached entry holds its
 * dma-buf reference, so the buffer can't be freed and reused under the same pointer while cached.
 */
#define NCACHE	4
static void __iomem *clcd;
static u32 orig_fb;
static struct shown cache[NCACHE];
static struct dma_buf *cur, *prev;	/* scanned now / one flip ago: never evicted */
static u64 tick;
static DEFINE_MUTEX(lock);
static struct miscdevice mdev;

/*
 * Queued flips. The callback runs in the fence's signalling path (interrupts off), so what it touches (cur, prev,
 * the CLCD, queued[]) is under the spinlock; the mutex, always taken first, covers the mapping cache.
 */
struct queued {
	struct dma_fence_cb cb;
	struct dma_fence *fence;	/* held until the slot is used again */
	struct dma_buf *buf;		/* NULL: free, or its flip is done */
	dma_addr_t addr;
	u64 seq;
};
static struct queued queued[NCACHE];
static DEFINE_SPINLOCK(flip_lock);
static DECLARE_WAIT_QUEUE_HEAD(flip_wq);
static u64 seq_next, seq_shown;
static ktime_t cur_since;		/* when cur was latched: prev is scanned until a frame later */
static unsigned int n_async, n_direct, n_dropped;
module_param(n_async, uint, 0444);
module_param(n_direct, uint, 0444);
module_param(n_dropped, uint, 0444);

static void shown_put(struct shown *s)
{
	if (!s->buf)
		return;
	dma_buf_unmap_attachment_unlocked(s->att, s->sgt, DMA_TO_DEVICE);
	dma_buf_detach(s->buf, s->att);
	dma_buf_put(s->buf);
	memset(s, 0, sizeof(*s));
}

/* a new mapping of buf into slot e (empty) */
static int shown_map(struct shown *e, struct dma_buf *buf)
{
	struct shown n = { .buf = buf };
	int err;

	n.att = dma_buf_attach(buf, mdev.this_device);
	if (IS_ERR(n.att))
		return PTR_ERR(n.att);
	n.sgt = dma_buf_map_attachment_unlocked(n.att, DMA_TO_DEVICE);
	if (IS_ERR(n.sgt)) {
		err = PTR_ERR(n.sgt);
		goto detach;
	}
	/* one contiguous block covering the frame */
	if (n.sgt->nents < 1 || sg_dma_len(n.sgt->sgl) < FRAME_BYTES) {
		err = -EFAULT;
		goto unmap;
	}
	n.addr = sg_dma_address(n.sgt->sgl);
	*e = n;
	return 0;
unmap:
	dma_buf_unmap_attachment_unlocked(n.att, n.sgt, DMA_TO_DEVICE);
detach:
	dma_buf_detach(buf, n.att);
	return err;
}

/* flip_lock held */
static void scan(struct dma_buf *buf, dma_addr_t addr)
{
	writel((u32)addr, clcd + CLCD_FB);
	writel(1, clcd + CLCD_LATCH);
	if (cur != buf) {
		prev = cur;
		cur = buf;
		cur_since = ktime_get();
	}
}

static bool is_queued(struct dma_buf *buf)
{
	for (int i = 0; i < NCACHE; i++)
		if (queued[i].buf == buf)
			return true;
	return false;
}

static void flip_cb(struct dma_fence *fence, struct dma_fence_cb *cb)
{
	struct queued *q = container_of(cb, struct queued, cb);
	unsigned long flags;

	spin_lock_irqsave(&flip_lock, flags);
	if (q->seq > seq_shown) {
		seq_shown = q->seq;
		scan(q->buf, q->addr);
		n_async++;
	} else {
		n_dropped++;	/* a later frame is up already */
	}
	q->buf = NULL;
	spin_unlock_irqrestore(&flip_lock, flags);
	wake_up_all(&flip_wq);
}

/* the mapping of buf, made if it isn't cached; the caller's reference to buf is consumed. mutex held */
static struct shown *shown_get(struct dma_buf *buf)
{
	struct shown *victim = NULL;
	unsigned long flags;
	int err;

	for (int i = 0; i < NCACHE; i++) {
		bool busy;

		if (cache[i].buf == buf) {
			dma_buf_put(buf);	/* the cached entry holds its own reference */
			return &cache[i];
		}
		spin_lock_irqsave(&flip_lock, flags);
		busy = cache[i].buf && (cache[i].buf == cur || cache[i].buf == prev || is_queued(cache[i].buf));
		spin_unlock_irqrestore(&flip_lock, flags);
		if (busy)
			continue;
		if (!victim || !cache[i].buf || (victim->buf && cache[i].used < victim->used))
			victim = &cache[i];
	}
	if (!victim) {
		dma_buf_put(buf);
		return ERR_PTR(-EBUSY);
	}
	shown_put(victim);
	err = shown_map(victim, buf);
	if (err) {
		dma_buf_put(buf);
		return ERR_PTR(err);
	}
	return victim;
}

static struct dma_buf *frame_get(int fd)
{
	struct dma_buf *buf = dma_buf_get(fd);

	if (!IS_ERR(buf) && buf->size < FRAME_BYTES) {
		dma_buf_put(buf);
		return ERR_PTR(-EINVAL);
	}
	return buf;
}

static long t4flip_show(int fd, bool queue)
{
	struct dma_buf *buf = frame_get(fd);
	struct dma_fence *fence = NULL;
	struct queued *q = NULL;
	struct shown *e;
	unsigned long flags;
	int err = 0;
	bool done;

	if (IS_ERR(buf))
		return PTR_ERR(buf);
	mutex_lock(&lock);
	if (!queue) {
		spin_lock_irqsave(&flip_lock, flags);
		done = buf == cur || is_queued(buf);
		spin_unlock_irqrestore(&flip_lock, flags);
		if (done) {
			dma_buf_put(buf);
			goto out;
		}
	}
	e = shown_get(buf);
	if (IS_ERR(e)) {
		err = PTR_ERR(e);
		goto out;
	}
	e->used = ++tick;
	if (queue) {
		/* the jobs that write the buffer (USAGE_WRITE: kernel and write fences) */
		err = dma_resv_get_singleton(buf->resv, DMA_RESV_USAGE_WRITE, &fence);
		if (err)
			goto out;
	}
	if (fence) {
		spin_lock_irqsave(&flip_lock, flags);
		for (int i = 0; i < NCACHE && !q; i++)
			if (!queued[i].buf)
				q = &queued[i];
		if (q) {
			/* reserved before the callback can run */
			swap(q->fence, fence);
			q->buf = buf;
			q->addr = e->addr;
			q->seq = ++seq_next;
		}
		spin_unlock_irqrestore(&flip_lock, flags);
		if (!q) {	/* every slot waits: can't happen with fewer than NCACHE buffers */
			dma_fence_wait(fence, false);
			dma_fence_put(fence);
			fence = NULL;
		} else {
			dma_fence_put(fence);	/* the slot's previous one */
			err = dma_fence_add_callback(q->fence, &q->cb, flip_cb);
			if (!err)
				goto out;
			err = 0;		/* -ENOENT: signalled already */
			spin_lock_irqsave(&flip_lock, flags);
			q->buf = NULL;
			if (q->seq > seq_shown) {
				seq_shown = q->seq;
				scan(buf, e->addr);
				n_direct++;
			}
			spin_unlock_irqrestore(&flip_lock, flags);
			wake_up_all(&flip_wq);
			goto out;
		}
	}
	spin_lock_irqsave(&flip_lock, flags);
	seq_shown = ++seq_next;
	scan(buf, e->addr);
	n_direct++;
	spin_unlock_irqrestore(&flip_lock, flags);
	wake_up_all(&flip_wq);
out:
	mutex_unlock(&lock);
	return err;
}

static bool in_use(struct dma_buf *buf, s64 *left)
{
	unsigned long flags;
	bool busy;

	spin_lock_irqsave(&flip_lock, flags);
	busy = buf == cur || is_queued(buf);
	*left = buf == prev ? FRAME_NS - ktime_to_ns(ktime_sub(ktime_get(), cur_since)) : 0;
	spin_unlock_irqrestore(&flip_lock, flags);
	return busy;
}

/* until fd's buffer can be drawn into: not queued, not scanned. A buffer that stays up (nothing queued after it)
 * would wait forever: the caller only asks for one a later frame replaces; 200 ms bounds a GPU reset. */
static long t4flip_retire(int fd)
{
	struct dma_buf *buf = frame_get(fd);
	s64 left = 0;
	long t;

	if (IS_ERR(buf))
		return PTR_ERR(buf);
	t = wait_event_interruptible_timeout(flip_wq, !in_use(buf, &left), msecs_to_jiffies(200));
	if (t > 0 && left > 0)
		usleep_range(div_s64(left, 1000), div_s64(left, 1000) + 500);
	dma_buf_put(buf);
	return t < 0 ? t : t ? 0 : -ETIMEDOUT;
}

static long t4flip_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case T4FLIP_SHOW:
		return t4flip_show((int)arg, false);
	case T4FLIP_QUEUE:
		return t4flip_show((int)arg, true);
	case T4FLIP_RETIRE:
		return t4flip_retire((int)arg);
	}
	return -ENOTTY;
}

static int t4flip_release(struct inode *i, struct file *f)
{
	unsigned long flags;

	mutex_lock(&lock);
	/* no flip after this: a callback that already ran, or runs now, has finished once remove_callback returns
	 * (it takes the fence's lock, which the signaller holds) */
	for (int j = 0; j < NCACHE; j++) {
		if (queued[j].fence) {
			dma_fence_remove_callback(queued[j].fence, &queued[j].cb);
			dma_fence_put(queued[j].fence);
		}
		memset(&queued[j], 0, sizeof(queued[j]));
	}
	spin_lock_irqsave(&flip_lock, flags);
	writel(orig_fb, clcd + CLCD_FB);	/* back to the iBEC/simpledrm framebuffer */
	writel(1, clcd + CLCD_LATCH);
	spin_unlock_irqrestore(&flip_lock, flags);
	for (int j = 0; j < NCACHE; j++)
		shown_put(&cache[j]);
	cur = prev = NULL;
	mutex_unlock(&lock);
	return 0;
}

static const struct file_operations fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = t4flip_ioctl,
	.release = t4flip_release,
};

static struct miscdevice mdev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "t4flip",
	.fops = &fops,
	.mode = 0666,
};

static int __init t4flip_init(void)
{
	int err;

	clcd = ioremap(CLCD_BASE, 0x1000);
	if (!clcd)
		return -ENOMEM;
	orig_fb = readl(clcd + CLCD_FB);
	err = misc_register(&mdev);
	if (err) {
		iounmap(clcd);
		return err;
	}
	/* the misc device maps the buffers: 32-bit DMA, no IOMMU (dma-direct = physical) */
	dma_coerce_mask_and_coherent(mdev.this_device, DMA_BIT_MASK(32));
	pr_info("t4flip: CLCD base %#x (original framebuffer)\n", orig_fb);
	return 0;
}

static void __exit t4flip_exit(void)
{
	misc_deregister(&mdev);
	iounmap(clcd);
}

module_init(t4flip_init);
module_exit(t4flip_exit);
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
