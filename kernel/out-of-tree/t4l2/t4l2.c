// SPDX-License-Identifier: GPL-2.0
/*
 * t4l2: the Cortex-A8's cache setup, and enable=1: turn the 512 KB L2 on (ACTLR.L2EN). Nothing in our boot chain does
 * (the kernel leaves it to the boot loader; iBoot hands over with it off, XNU sets the bit itself at start and again
 * after its cache-off sections). One-shot, never stays loaded. The caches are cleaned and invalidated by set/way first,
 * so the L2 starts empty. The L2 auxiliary control (RAM latencies) stays as the firmware left it.
 */
#include <linux/log2.h>
#include <linux/module.h>
#define RD(op1, crn, crm, op2) ({ u32 v_; asm volatile("mrc p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 : "=r"(v_)); v_; })
static int enable;
module_param(enable, int, 0);
/* clean + invalidate all of a cache level by set/way (DCCISW) */
static void flush_level(u32 lvl, u32 c)
{
	u32 ways = ((c >> 3) & 0x3ff) + 1, sets = ((c >> 13) & 0x7fff) + 1, shift = (c & 7) + 4, ws = 32 - ilog2(ways);

	for (u32 w = 0; w < ways; w++)
		for (u32 s = 0; s < sets; s++)
			asm volatile("mcr p15, 0, %0, c7, c14, 2" : : "r"(w << ws | s << shift | lvl << 1));
	asm volatile("dsb\n\tisb");
}
static u32 ccsidr(u32 sel)
{
	asm volatile("mcr p15, 2, %0, c0, c0, 0\n\tisb" : : "r"(sel));
	return RD(1, c0, c0, 0);
}
static void show(const char *n, u32 c)
{
	u32 line = 16 << (c & 7), ways = ((c >> 3) & 0x3ff) + 1, sets = ((c >> 13) & 0x7fff) + 1;

	pr_info("t4l2: %s %u KB (%u ways, %u sets, %u byte lines) raw %08x\n", n, line * ways * sets / 1024, ways, sets, line, c);
}
static int __init t4l2_init(void)
{
	unsigned long f;
	u32 actlr, sctlr, clidr, l2ctl, l1d, l1i, l2, prrr, nmrr, ttbr0, ttbcr, midr;

	local_irq_save(f);
	midr = RD(0, c0, c0, 0); sctlr = RD(0, c1, c0, 0); actlr = RD(0, c1, c0, 1); clidr = RD(1, c0, c0, 1);
	l1d = ccsidr(0); l1i = ccsidr(1); l2 = ccsidr(2); ccsidr(0);
	if (enable && (midr & 0xff0ffff0) == 0x410fc080 && !(actlr & 2)) {
		flush_level(0, l1d);
		flush_level(1, l2);
		asm volatile("dsb\n\tmcr p15, 0, %0, c1, c0, 1\n\tisb\n\tdsb" : : "r"(actlr | 2));
		actlr = RD(0, c1, c0, 1);
	}
	l2ctl = RD(1, c9, c0, 2); prrr = RD(0, c10, c2, 0); nmrr = RD(0, c10, c2, 1); ttbr0 = RD(0, c2, c0, 0); ttbcr = RD(0, c2, c0, 2);
	local_irq_restore(f);
	pr_info("t4l2: MIDR %08x SCTLR %08x (M %u C %u Z %u I %u) CLIDR %08x\n", midr, sctlr, sctlr & 1, sctlr >> 2 & 1, sctlr >> 11 & 1, sctlr >> 12 & 1, clidr);
	pr_info("t4l2: ACTLR %08x: L2EN %u, IBE %u, L1NEON %u, L1ALIAS %u\n", actlr, actlr >> 1 & 1, actlr >> 6 & 1, actlr >> 5 & 1, actlr & 1);
	pr_info("t4l2: L2 aux control %08x, PRRR %08x NMRR %08x TTBR0 %08x TTBCR %08x\n", l2ctl, prrr, nmrr, ttbr0, ttbcr);
	show("L1 data", l1d); show("L1 code", l1i); show("L2", l2);
	return -EAGAIN;
}
module_init(t4l2_init);
MODULE_DESCRIPTION("Cortex-A8 cache setup, L2 enable");
MODULE_LICENSE("GPL");
