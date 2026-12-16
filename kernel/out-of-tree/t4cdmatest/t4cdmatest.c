// SPDX-License-Identifier: GPL-2.0
/*
 * t4cdmatest (2026-12-15): one-shot experiment: play a 1 kHz tone from memory into the I2S0 TX FIFO by CDMA.
 * Recipe from iOS 6.1.3 n92: DeviceTree i2s0 dma-channels = { req 0x1a, fifo 0x84500410, burst 4 | width 4,
 * peripheral 4 } and AppleSamsungI2S starts TX with TXCOM = 2 (i2s-version 2). Channel: a free one (NAND uses
 * blocks 3/4). Polls the channel (no IRQ), logs progress, stops the channel, restores TXCOM.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/module.h>

static int chan = 6;		module_param(chan, int, 0444);
static int peri = 4;		module_param(peri, int, 0444);
static int txcom = 2;		module_param(txcom, int, 0444);
static int cfg = -1;		module_param(cfg, int, 0444);	/* override CCONFIG */
static int ms = 1500;		module_param(ms, int, 0444);
static int seglen = 16384;	module_param(seglen, int, 0444);
/* iOS 5.1.1 AppleSamsungI2S configure() with the DT i2s0/audio0 table (2026-12-15): CON = 0x181, TXCON = 0x03000081,
 * reg 0x3c = 1, TXCOM = 6 at start (0x810 = 0xe8000300 is already set). -1 = leave as is. Restored afterwards. */
static int con = -1;		module_param(con, int, 0444);
static int txcon = -1;		module_param(txcon, int, 0444);
static int r3c = -1;		module_param(r3c, int, 0444);
/* AppleCDMA (5.1.1 kext, 2026-12-15): the DT dma-channels FIRST word is the CDMA channel (I2S0 TX = 0x1a: CSR at
 * 0x1a << 12), DCR = width | burst | dir | peri (last word) << 16 | 0x80, size register 0, start CSR = 0x19. */
static int csize = -1;		module_param(csize, int, 0444);	/* -1: bytes */
static int start = 0x1C0009;	module_param(start, int, 0444);
static int loop;		module_param(loop, int, 0444);	/* 1: circular chain, no LAST flag */

#define CDMA_BASE	0x87000000
#define I2S0_BASE	0x84500400
#define NSEG		12

struct seg { u32 next, flags, addr, len, iv[4]; };

static struct miscdevice mdev = { .minor = MISC_DYNAMIC_MINOR, .name = "t4cdmatest" };

static int __init t4cdmatest_init(void)
{
	void __iomem *cdma = ioremap(CDMA_BASE, 0x40000), *i2s = ioremap(I2S0_BASE, 0x1000), *ch;
	size_t bytes = (size_t)NSEG * seglen;
	struct seg *segs;
	dma_addr_t sp, bp;
	u32 *buf, old_txcom, old_con, old_txcon, c;
	int i, err;

	if (!cdma || !i2s)
		return -ENOMEM;
	err = misc_register(&mdev);
	if (err)
		goto unmap;
	dma_coerce_mask_and_coherent(mdev.this_device, DMA_BIT_MASK(32));
	buf = dma_alloc_coherent(mdev.this_device, bytes, &bp, GFP_KERNEL);
	segs = dma_alloc_coherent(mdev.this_device, sizeof(*segs) * (NSEG + 1), &sp, GFP_KERNEL);
	if (!buf || !segs) {
		err = -ENOMEM;
		goto free;
	}
	for (i = 0; i < bytes / 4; i++) {	/* 1 kHz square-ish tone (44 frames a cycle), quiet: +-0x1800 */
		s16 v = (i % 44) < 22 ? 0x1800 : -0x1800;
		buf[i] = ((u32)(u16)v << 16) | (u16)v;
	}
	for (i = 0; i < NSEG; i++) {
		segs[i].next = sp + (i + 1) * sizeof(*segs);
		segs[i].flags = 3 | (i == NSEG - 1 && !loop ? 0x100 : 0);
		if (loop && i == NSEG - 1)
			segs[i].next = sp;
		segs[i].addr = bp + (size_t)i * seglen;
		segs[i].len = seglen;
	}
	segs[NSEG].flags = 0;
	wmb();

	ch = cdma + chan * 0x1000;
	c = cfg >= 0 ? cfg : ((peri & 0x3f) << 16) | (2 << 4) /* burst 4 */ | (2 << 2) /* 4 bytes */ | (1 << 1) /* to device */;
	pr_info("t4cdmatest: segs at %08x (seg size %zu) chan %d status bits 0x%08x, cfg 0x%08x, txcom %d, %zu bytes\n", (u32)sp, sizeof(*segs), chan,
		readl(cdma + 0x10), c, txcom, bytes);
	if (!(readl(cdma + 0x10) & BIT(chan)))
		writel(BIT(chan), cdma + 0x0);	/* clock the channel */
	udelay(10);
	old_txcom = readl(i2s + 0x08);
	old_con = readl(i2s + 0x00);
	old_txcon = readl(i2s + 0x04);
	pr_info("t4cdmatest: before: con 0x%08x txcon 0x%08x txcom 0x%x 3c 0x%08x 810 0x%08x\n", old_con, old_txcon,
		old_txcom, readl(i2s + 0x3c), readl(i2s + 0x410));
	if (txcon >= 0)
		writel(txcon, i2s + 0x04);
	if (r3c >= 0)
		writel(r3c, i2s + 0x3c);
	if (con >= 0)
		writel(con, i2s + 0x00);
	writel(2, ch + 0x0);
	writel(c, ch + 0x4);
	writel(I2S0_BASE + 0x10, ch + 0x8);
	writel(csize >= 0 ? csize : bytes, ch + 0xc);
	writel(sp, ch + 0x14);
	writel(start, ch + 0x0);	/* start: 0x1C0009 openiboot/NAND, 0x19 AppleCDMA */
	writel(txcom, i2s + 0x08);	/* I2S TX with DMA requests (AppleSamsungI2S) */
	for (i = 0; i < ms / 100; i++) {
		pr_info("t4cdmatest: %4d ms: st %08x sz %u seg %08x [10]=%08x [18]=%08x [1c]=%08x [20]=%08x i2s st %08x txcom %x\n",
			i * 100, readl(ch + 0x0), readl(ch + 0xc), readl(ch + 0x14), readl(ch + 0x10), readl(ch + 0x18),
			readl(ch + 0x1c), readl(ch + 0x20), readl(i2s + 0x3c), readl(i2s + 0x08));
		msleep(100);
	}
	writel(2, ch + 0x0);		/* abort */
	for (i = 0; i < 100 && ((readl(ch + 0x0) >> 16) & 3) == 1; i++)
		udelay(100);
	writel(old_txcom, i2s + 0x08);
	if (txcon >= 0)
		writel(old_txcon, i2s + 0x04);
	if (con >= 0)
		writel(old_con, i2s + 0x00);
	pr_info("t4cdmatest: done: status 0x%08x left %u, txcom restored 0x%x\n", readl(ch + 0x0), readl(ch + 0xc), old_txcom);
	err = -EAGAIN;	/* one-shot: never stays loaded */
free:
	if (buf)
		dma_free_coherent(mdev.this_device, bytes, buf, bp);
	if (segs)
		dma_free_coherent(mdev.this_device, sizeof(*segs) * (NSEG + 1), segs, sp);
	misc_deregister(&mdev);
unmap:
	iounmap(cdma);
	iounmap(i2s);
	return err;
}

module_init(t4cdmatest_init);
MODULE_LICENSE("GPL");
