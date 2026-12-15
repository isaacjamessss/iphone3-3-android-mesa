// SPDX-License-Identifier: GPL-2.0
/*
 * t4flip: zero-copy scanout for the iPhone 4 (A4 CLCD). /dev/t4flip, ioctl T4FLIP_SHOW(dma-buf fd):
 * the buffer must be one physically contiguous block of at least a 640x960 XRGB8888 frame (a CMA
 * dma-heap buffer); the CLCD's base register (0x89004044) is pointed at it and latched (0x8900404c = 1),
 * as the boot script does for the iBEC framebuffer. Replaces simpledrm's 2.4 MB copy a frame (DIRTYFB:
 * 19.6 ms average, trace 2026-12-14). The last two shown buffers stay mapped; closing the device puts
 * the original framebuffer back.
 */
#include <linux/dma-buf.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/scatterlist.h>
#include <linux/uaccess.h>

#define CLCD_BASE	0x89004000
#define CLCD_FB		0x44
#define CLCD_LATCH	0x4c
#define FRAME_BYTES	(640 * 960 * 4)
#define T4FLIP_SHOW	_IOW('t', 1, int)

struct shown {
	struct dma_buf *buf;
	struct dma_buf_attachment *att;
	struct sg_table *sgt;
};

static void __iomem *clcd;
static u32 orig_fb;
static struct shown cur, prev;
static DEFINE_MUTEX(lock);
static struct miscdevice mdev;

static void shown_put(struct shown *s)
{
	if (!s->buf)
		return;
	dma_buf_unmap_attachment_unlocked(s->att, s->sgt, DMA_TO_DEVICE);
	dma_buf_detach(s->buf, s->att);
	dma_buf_put(s->buf);
	memset(s, 0, sizeof(*s));
}

static long t4flip_show(int fd)
{
	struct shown n = { };
	dma_addr_t addr;
	int err;

	n.buf = dma_buf_get(fd);
	if (IS_ERR(n.buf))
		return PTR_ERR(n.buf);
	if (n.buf->size < FRAME_BYTES) {
		err = -EINVAL;
		goto put;
	}
	n.att = dma_buf_attach(n.buf, mdev.this_device);
	if (IS_ERR(n.att)) {
		err = PTR_ERR(n.att);
		goto put;
	}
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
	addr = sg_dma_address(n.sgt->sgl);
	mutex_lock(&lock);
	writel((u32)addr, clcd + CLCD_FB);
	writel(1, clcd + CLCD_LATCH);
	shown_put(&prev);	/* two frames back: no longer scanned */
	prev = cur;
	cur = n;
	mutex_unlock(&lock);
	return 0;
unmap:
	dma_buf_unmap_attachment_unlocked(n.att, n.sgt, DMA_TO_DEVICE);
detach:
	dma_buf_detach(n.buf, n.att);
put:
	dma_buf_put(n.buf);
	return err;
}

static long t4flip_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	if (cmd != T4FLIP_SHOW)
		return -ENOTTY;
	return t4flip_show((int)arg);
}

static int t4flip_release(struct inode *i, struct file *f)
{
	mutex_lock(&lock);
	writel(orig_fb, clcd + CLCD_FB);	/* back to the iBEC/simpledrm framebuffer */
	writel(1, clcd + CLCD_LATCH);
	shown_put(&prev);
	shown_put(&cur);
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
