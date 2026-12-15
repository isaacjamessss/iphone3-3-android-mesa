// SPDX-License-Identifier: GPL-2.0-only
/*
 * t4nand: iPhone 4 (n92, S5L8930) NAND on mainline Linux (2026-12-12).
 * Port of the iDroid 3.0 stack proven on 2026-12-06: CDMA (cdma.c) -> H2FMI (h2fmi.c)
 * -> apple_nand/vfl glue (api.c) -> t4ftl (VSVFL + YAFTL + LwVM block devices).
 * No DT node: fixed SoC addresses, CDMA IRQs mapped through the VIC1 domain.
 *
 *   modprobe t4nand            (read-only; writes need writes=1 AND apple_flash_allow_write=1)
 *   cat /sys/kernel/debug/t4nand/info
 *   echo attach > /sys/kernel/debug/t4nand/ftl   -> /dev/t4sys, /dev/t4data
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/irqdomain.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "t4nand.h"

#define PA_PMGR0	0xBF100000
#define PMGR_GATE(i)	(0x1010 + 4 * (i))
#define GATE_CDMA	0x14
#define GATE_FMI0	0x27
#define GATE_FMI0_BCH	0x28
#define GATE_FMI1	0x29
#define GATE_FMI1_BCH	0x2A

#define PA_CDMA		0x87000000
#define SZ_CDMA		0x26000
#define PA_CDMA_AES	0x87800000
#define SZ_CDMA_AES	0x9000
#define CDMA_CHANNELS	8	/* only 4-7 used (FMI0: 4/5, FMI1: 6/7) */
#define CDMA_VIC1_LINE0	17	/* channel 0 = IRQ 0x31 = VIC1 line 17 */

static const phys_addr_t fmi_pa[2][3] = {
	{ 0x81200000, 0x81240000, 0x81280000 },
	{ 0x81300000, 0x81340000, 0x81380000 },
};

static void __iomem *pmgr;
static struct platform_device *pdev;
static struct dentry *dbg;
static DEFINE_MUTEX(probe_lock);
static u32 sel_ce, sel_page;
static int started;

static struct apple_vfl vfl = { .max_devices = 2 };
static struct h2fmi_smth smth_i4 = { { 0, 0, 0, 3, 4, 3, 4, 0 }, { 0xF0F, 0, 0 } };
static struct h2fmi_platform_data pdata[2] = {
	{ .ecc_step_shift = 10, .dma0 = 4, .dma1 = 5, .pid0 = 1, .pid1 = 2, .vfl = &vfl, .smth = &smth_i4 },
	{ .ecc_step_shift = 10, .dma0 = 6, .dma1 = 7, .pid0 = 3, .pid1 = 4, .vfl = &vfl, .smth = &smth_i4 },
};

/* ---- PMGR ---------------------------------------------------------------- */
static int t4_gate_on(int idx)
{
	void __iomem *r = pmgr + PMGR_GATE(idx);
	int i;

	writel(readl(r) | 0xF, r);
	for (i = 0; i < 100000; i++) {
		u32 v = readl(r);

		if (((v ^ (v >> 4)) & 0xF) == 0)
			return 0;
		udelay(1);
	}
	pr_err("t4nand: gate 0x%02x timeout (0x%08x)\n", idx, readl(r));
	return -ETIMEDOUT;
}

void t4_gate_reset(int idx)
{
	void __iomem *r = pmgr + PMGR_GATE(idx);

	writel(readl(r) | BIT(31), r);
	udelay(25);
	writel(readl(r) & ~BIT(31), r);
}

/* openiBoot plat-a4/clock.c, only what LPERF1 (clock 33) needs */
struct a4clk { u16 reg; u8 div; u8 src[4]; };
static const struct a4clk a4clocks[] = {
	[5] = { 0x40, 1, { 1, 2, 3, 0 } },
	[6] = { 0x40, 2, { 5, 5, 5, 5 } },
	[7] = { 0x40, 3, { 1, 2, 3, 0 } },
	[8] = { 0x40, 4, { 1, 2, 3, 0 } },
	[9] = { 0x40, 5, { 1, 2, 3, 0 } },
	[10] = { 0x44, 1, { 7, 8, 3, 0 } },
	[11] = { 0x48, 1, { 7, 8, 3, 0 } },
	[12] = { 0x4C, 1, { 7, 8, 3, 0 } },
	[13] = { 0x50, 1, { 7, 8, 3, 0 } },
	[14] = { 0x54, 1, { 7, 8, 3, 0 } },
	[15] = { 0x70, 0, { 0xA, 0xB, 0xC, 0xD } },
	[16] = { 0x70, 1, { 0xF, 0xF, 0xF, 0xF } },
	[17] = { 0x70, 2, { 0xF, 0xF, 0xF, 0xF } },
	[18] = { 0x74, 0, { 0xA, 0xB, 0xC, 0xD } },
	[19] = { 0x74, 1, { 0x12, 0x12, 0x12, 0x12 } },
	[20] = { 0x78, 1, { 9, 9, 9, 9 } },
	[33] = { 0xA8, 0, { 0xF, 0x10, 0x14, 0x12 } },
};
static const struct { u32 mask, shift; } a4div[] = {
	{ 0, 0 }, { 0x1F, 0 }, { 0x1F00, 8 }, { 0x3E000, 13 }, { 0x7C0000, 18 }, { 0xF800000, 23 } };

static u64 a4_pll(int n)
{
	static const u16 con0[4] = { 0x00, 0x08, 0x10, 0x20 };
	u32 c = readl(pmgr + con0[n]);

	if (!(c & BIT(31)))
		return 0;
	return div64_u64((u64)((c >> 3) & 0x3FF) * 48000000ull, (u64)((c >> 14) & 0x3F) << (c & 7));
}

static u64 a4_freq(int n, int depth)
{
	const struct a4clk *k;
	u32 conf, d;
	u64 f;

	if (n == 0)
		return 24000000;
	if (n <= 4)
		return a4_pll(n - 1);
	if (n >= ARRAY_SIZE(a4clocks) || !a4clocks[n].reg || depth > 8)
		return 0;
	k = &a4clocks[n];
	conf = readl(pmgr + k->reg);
	f = a4_freq(k->src[(conf >> 28) & 3], depth + 1);
	if (k->div) {
		d = (conf & a4div[k->div].mask) >> a4div[k->div].shift;
		f = d ? div64_u64((n == 5 ? 4 : 1) * f, d) : 0;
	}
	return f;
}

static ulong lperf1_hz;
module_param(lperf1_hz, ulong, 0444);
MODULE_PARM_DESC(lperf1_hz, "override the NAND timing clock (0 = read the PMGR)");

u64 t4_lperf1_hz(void)
{
	if (!lperf1_hz)
		lperf1_hz = a4_freq(33, 0);
	return lperf1_hz;
}

/* ---- bring-up ------------------------------------------------------------- */
static int map_cdma_irqs(int *irqs)
{
	struct device_node *np;
	struct irq_domain *d;
	int ch;

	np = of_find_compatible_node(NULL, NULL, "arm,pl192-vic");
	while (np) {
		struct resource r;

		if (!of_address_to_resource(np, 0, &r) && r.start == 0xBF210000)
			break;
		np = of_find_compatible_node(np, NULL, "arm,pl192-vic");
	}
	if (!np)
		return -ENODEV;
	d = irq_find_host(np);
	of_node_put(np);
	if (!d)
		return -ENODEV;
	for (ch = 4; ch < CDMA_CHANNELS; ch++) {
		irqs[ch] = irq_create_mapping(d, CDMA_VIC1_LINE0 + ch);
		if (!irqs[ch])
			return -EINVAL;
	}
	return 0;
}

static int t4nand_start(void)
{
	static const int gates[] = { GATE_CDMA, GATE_FMI0, GATE_FMI0_BCH, GATE_FMI1, GATE_FMI1_BCH };
	int irqs[CDMA_CHANNELS] = { 0 };
	void __iomem *cdma, *cdma_aes, *r[3];
	int i, b, ret;

	for (i = 0; i < ARRAY_SIZE(gates); i++) {
		ret = t4_gate_on(gates[i]);
		if (ret)
			return ret;
	}
	pr_info("t4nand: gates on, lperf1 %llu Hz\n", (unsigned long long)t4_lperf1_hz());
	ret = map_cdma_irqs(irqs);
	if (ret) {
		pr_err("t4nand: CDMA irq mapping failed %d\n", ret);
		return ret;
	}
	cdma = devm_ioremap(&pdev->dev, PA_CDMA, SZ_CDMA);
	cdma_aes = devm_ioremap(&pdev->dev, PA_CDMA_AES, SZ_CDMA_AES);
	if (!cdma || !cdma_aes)
		return -ENOMEM;
	ret = t4_cdma_init(pdev, cdma, cdma_aes, irqs, CDMA_CHANNELS);
	if (ret)
		return ret;
	apple_vfl_init(&vfl);
	if (!vfl.devices || !vfl.chips)
		return -ENOMEM;
	for (b = 0; b < 2; b++) {
		for (i = 0; i < 3; i++) {
			r[i] = devm_ioremap(&pdev->dev, fmi_pa[b][i], 0x1000);
			if (!r[i])
				return -ENOMEM;
		}
		ret = t4_h2fmi_init(pdev, b, &pdata[b], r[0], r[1], r[2], fmi_pa[b][0],
				    b ? GATE_FMI1 : GATE_FMI0, b ? GATE_FMI1_BCH : GATE_FMI0_BCH);
		pr_info("t4nand: bus %d: %d\n", b, ret);
		if (ret)
			return ret;
	}
	ret = apple_vfl_register(&vfl, APPLE_VFL_NEW_STYLE);
	pr_info("t4nand: %d buses, %d chips (%d)\n", vfl.num_devices, vfl.num_chips, ret);
	return ret;
}

/* ---- debugfs -------------------------------------------------------------- */
static int info_show(struct seq_file *m, void *v)
{
	static const struct { const char *n; int k; } k[] = {
		{ "num_ce", NAND_NUM_CE }, { "bitmap", NAND_BITMAP },
		{ "blocks_per_ce", NAND_BLOCKS_PER_CE }, { "pages_per_block", NAND_PAGES_PER_BLOCK },
		{ "page_size", NAND_PAGE_SIZE }, { "oob_alloc", NAND_OOB_ALLOC },
		{ "bytes_per_spare", NAND_BYTES_PER_SPARE }, { "ecc_bits", NAND_ECC_BITS },
	};
	char *st = kmalloc(PAGE_SIZE, GFP_KERNEL);
	int i, d;

	if (!st)
		return -ENOMEM;

	seq_printf(m, "started %d lperf1 %lu devices %d chips %d\n", started, lperf1_hz,
		   vfl.num_devices, vfl.num_chips);
	for (i = 0; started && i < ARRAY_SIZE(k); i++) {
		seq_printf(m, "%-16s", k[i].n);
		for (d = 0; d < vfl.num_devices; d++)
			seq_printf(m, "  bus%d %d", d, apple_nand_get(vfl.devices[d], k[i].k));
		seq_putc(m, '\n');
	}
	for (i = 0; i < vfl.num_chips; i++)
		seq_printf(m, "chip %d: bus %d ce %d\n", i, vfl.chips[i].bus, vfl.chips[i].chip);
	t4ftl_stats(st, PAGE_SIZE);
	seq_puts(m, st);
	t4_h2fmi_stats(st, PAGE_SIZE);
	seq_puts(m, st);
	kfree(st);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(info);

/* raw: write "CE PAGE", read back s32 result + page + oob (default AES per apple_flash_aes) */
static ssize_t raw_write(struct file *f, const char __user *u, size_t n, loff_t *p)
{
	char b[32];

	if (n >= sizeof(b) || copy_from_user(b, u, n))
		return -EINVAL;
	b[n] = 0;
	mutex_lock(&probe_lock);
	n = sscanf(b, "%u %u", &sel_ce, &sel_page) == 2 ? n : -EINVAL;
	mutex_unlock(&probe_lock);
	return n;
}

static ssize_t raw_read(struct file *f, char __user *u, size_t n, loff_t *pos)
{
	int psz, osz;
	size_t total;
	u8 *buf, *d, *o;
	s32 ret;
	ssize_t r;

	if (!started)
		return -ENODEV;
	psz = vfl.get(&vfl, NAND_PAGE_SIZE);
	osz = vfl.get(&vfl, NAND_OOB_ALLOC);
	total = 4 + psz + osz;
	if (*pos >= total)
		return 0;
	buf = kzalloc(total, GFP_KERNEL);
	d = kmalloc(psz, GFP_KERNEL);
	o = kmalloc(max(osz, 64), GFP_KERNEL);
	if (!buf || !d || !o) {
		r = -ENOMEM;
		goto out;
	}
	mutex_lock(&probe_lock);
	ret = apple_vfl_read_nand_page(&vfl, sel_ce, sel_page, d, o);
	mutex_unlock(&probe_lock);
	memcpy(buf, &ret, 4);
	memcpy(buf + 4, d, psz);
	memcpy(buf + 4 + psz, o, osz);
	r = simple_read_from_buffer(u, n, pos, buf, total);
out:
	kfree(buf);
	kfree(d);
	kfree(o);
	return r;
}

/* 2026-12-14: the same counters without debugfs: cat /sys/module/t4nand/parameters/stats */
static int stats_get(char *buf, const struct kernel_param *kp)
{
	int n = t4ftl_stats(buf, PAGE_SIZE);

	return n + t4_h2fmi_stats(buf + n, PAGE_SIZE - n);
}
static const struct kernel_param_ops stats_ops = { .get = stats_get };
module_param_cb(stats, &stats_ops, NULL, 0444);
MODULE_PARM_DESC(stats, "t4ftl + h2fmi counters (read-only)");

static const struct file_operations raw_fops = { .write = raw_write, .read = raw_read };

static ssize_t ftl_write(struct file *f, const char __user *u, size_t n, loff_t *p)
{
	char b[16];
	int ret;

	if (n >= sizeof(b) || copy_from_user(b, u, n))
		return -EINVAL;
	b[n] = 0;
	if (strncmp(b, "attach", 6) || !started)
		return -EINVAL;
	ret = t4ftl_attach(&vfl);
	pr_info("t4nand: ftl attach %d\n", ret);
	return ret ? ret : n;
}

static const struct file_operations ftl_fops = { .write = ftl_write };

static bool autoattach;
module_param(autoattach, bool, 0444);
MODULE_PARM_DESC(autoattach, "attach the FTL at load (block devices without debugfs)");

static int __init t4nand_init(void)
{
	int ret;

	if (!of_machine_is_compatible("samsung,s5l8930"))
		return -ENODEV;
	pmgr = ioremap(PA_PMGR0, 0x6000);
	if (!pmgr)
		return -ENOMEM;
	pdev = platform_device_register_simple("t4nand", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		iounmap(pmgr);
		return PTR_ERR(pdev);
	}
	ret = dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (!ret && !devres_open_group(&pdev->dev, NULL, GFP_KERNEL))
		ret = -ENOMEM;
	if (!ret)
		ret = t4nand_start();
	started = !ret;
	dbg = debugfs_create_dir("t4nand", NULL);
	debugfs_create_file("info", 0444, dbg, NULL, &info_fops);
	debugfs_create_file("raw", 0600, dbg, NULL, &raw_fops);
	debugfs_create_file("ftl", 0200, dbg, NULL, &ftl_fops);
	pr_info("t4nand: start %d\n", ret);
	if (started && autoattach)
		pr_info("t4nand: autoattach %d\n", t4ftl_attach(&vfl));
	return 0;	/* stay loaded for debugfs even on failure (no unload: see below) */
}
module_init(t4nand_init);
/* no module_exit on purpose: DMA/FTL teardown is not implemented, unloading is unsafe */

MODULE_DESCRIPTION("iPhone 4 NAND (H2FMI + VSVFL + YAFTL + LwVM)");
MODULE_LICENSE("GPL");
