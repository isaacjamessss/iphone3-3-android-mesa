/**
 * Copyright (c) 2011 Richard Ian Taylor.
 *
 * This file is part of the iDroid Project. (http://www.idroidproject.org).
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <linux/module.h>
#include <linux/mtd/rawnand.h>
#include <linux/math64.h>
#include <linux/platform_device.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/slab.h>
#include <linux/err.h>
#include <linux/log2.h>
#include <linux/kernel.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/dma-mapping.h>
#include "apple_flash.h"

#include "h2fmi.h"
#include "cdma.h"
#include "regs-h2fmi.h"
#include "t4nand.h"

#define H2FMI_MAX_CHIPS			8

/*
 * 2026-12-14: page reads without burning the CPU.  Data and metadata already
 * move by CDMA (data FIFO +0x14 and meta FIFO +0x18, one channel each); what
 * cost the CPU was the read state machine, re-run in a tight loop through
 * tR, the page transfer and the ECC pass (~1 ms per 8 KiB page, ~100 % of
 * the core while reading).  read_wait:
 *   0  legacy: tight loop (identical to before)
 *   1  spin read_spin_us after the last progress, then usleep_range(read_sleep_us, 2x)
 *   2  as 1, and while the page transfer runs sleep on the data channel's
 *      CDMA completion IRQ (the same IRQ cdma_wait() already sleeps on)
 * Modes 1/2 also give up after 2 s (-ETIMEDOUT) instead of hanging.  They
 * only change WHEN the status registers are looked at, never what is written.
 */
static int read_wait;
module_param(read_wait, int, 0644);
MODULE_PARM_DESC(read_wait, "page read wait: 0 busy loop (legacy), 1 spin+sleep, 2 spin+sleep+DMA IRQ");
static uint read_spin_us = 10;
module_param(read_spin_us, uint, 0644);
MODULE_PARM_DESC(read_spin_us, "read_wait>=1: spin this long after progress before sleeping");
static uint read_sleep_us = 20;
module_param(read_sleep_us, uint, 0644);
MODULE_PARM_DESC(read_sleep_us, "read_wait>=1: sleep step (usleep_range(x, 2x))");

static struct {
	unsigned long reads, polls, sleeps, dma_irq, dma_irq_to, timeouts;
	u64 ns;			/* time inside h2fmi_read_pages */
	u32 max_us;
} h2st;

/*
 * 2026-12-14 (writes): per-phase time of every program / erase, for finding
 * where ~11.7 ms per 8 KiB page goes when tPROG is 1-2 ms.
 *   w_lock   waiting for the bus (incl. finishing an async program on it)
 *   w_setup  reset + WP off + format + CE + address + SEQIN
 *   w_xfer   data DMA + "page in the page register" (CSTS bit 1) + cdma_wait
 *   w_cmd    PAGEPROG issue (NREQ 2)
 *   w_prog   status polling until ready = tPROG as we see it (+ sleep overshoot)
 *   w_tail   cdma_cancel x2, unmap, WP on, bus off
 * polls = status reads, sleep_* = usleep_range() calibration (load time).
 */
struct h2acc { unsigned long n; u64 ns; u32 max_us; };
static struct {
	struct h2acc lock, setup, xfer, cmd, prog, tail, erase, erase_prog, cancel;
	unsigned long prog_polls, async_started, async_finished, async_fail, finish_on_entry;
	u32 sleep50_avg, sleep50_max, sleep1000_avg;
} h2w;

static void h2acc_add(struct h2acc *a, ktime_t t0)
{
	u64 ns = ktime_to_ns(ktime_sub(ktime_get(), t0));

	a->n++;
	a->ns += ns;
	if(div_u64(ns, 1000) > a->max_us)
		a->max_us = div_u64(ns, 1000);
}

static u32 h2acc_avg(const struct h2acc *a)
{
	return a->n ? (u32)div64_u64(a->ns, (u64)a->n * 1000) : 0;
}

/* status polling after PAGEPROG / ERASE: optional first sleep, then the step */
static uint status_sleep_us = 50;
module_param(status_sleep_us, uint, 0644);
MODULE_PARM_DESC(status_sleep_us, "program/erase status poll step (usleep_range(x, 2x)), was 50; 0 = poll + cond_resched (only if sleeps cost a jiffy)");
static uint prog_presleep_us;
module_param(prog_presleep_us, uint, 0644);
MODULE_PARM_DESC(prog_presleep_us, "sleep this long once before polling program status (0 = poll at once)");
static uint write_dma_irq;
module_param(write_dma_irq, uint, 0644);
MODULE_PARM_DESC(write_dma_irq, "1: wait for the write data DMA on its CDMA IRQ before polling CSTS (else spin 20 us + sleep)");

int t4_h2fmi_stats(char *buf, int len)
{
	int n = scnprintf(buf, len, "h2fmi: read_wait %d reads %lu avg_us %llu max_us %u spins %lu sleeps %lu "
			"dma_irq_waits %lu dma_irq_timeouts %lu read_timeouts %lu\n", read_wait,
			h2st.reads, h2st.reads ? div64_u64(h2st.ns, h2st.reads * 1000) : 0, h2st.max_us,
			h2st.polls, h2st.sleeps, h2st.dma_irq, h2st.dma_irq_to, h2st.timeouts);
#define A(x) h2w.x.n, h2acc_avg(&h2w.x), h2w.x.max_us
	n += scnprintf(buf + n, len - n,
		"h2fmi-w: progs %lu avg_us lock %u setup %u xfer %u cmd %u prog %u (max %u) tail %u; "
		"status_polls/prog %lu; cancel n %lu avg %u max %u; erase n %lu avg %u max %u (status %u)\n"
		"h2fmi-w: async started %lu finished %lu failed %lu finished_on_entry %lu; "
		"usleep_range(50,100) took avg %u max %u us, usleep_range(1000,1100) %u us\n",
		h2w.prog.n, h2acc_avg(&h2w.lock), h2acc_avg(&h2w.setup), h2acc_avg(&h2w.xfer),
		h2acc_avg(&h2w.cmd), h2acc_avg(&h2w.prog), h2w.prog.max_us, h2acc_avg(&h2w.tail),
		h2w.prog.n + h2w.erase.n ? h2w.prog_polls / (h2w.prog.n + h2w.erase.n) : 0,
		A(cancel), A(erase), h2acc_avg(&h2w.erase_prog),
		h2w.async_started, h2w.async_finished, h2w.async_fail, h2w.finish_on_entry,
		h2w.sleep50_avg, h2w.sleep50_max, h2w.sleep1000_avg);
#undef A
	return n;
}

/* load time: what a short sleep really costs here (HZ=100: 10 ms if hrtimers are not high-res) */
static void h2fmi_calibrate_sleep(void)
{
	static int done;
	u64 sum = 0;
	int i;

	if(done)
		return;
	done = 1;
	for(i = 0; i < 8; i++)
	{
		ktime_t t = ktime_get();
		u32 us;

		usleep_range(50, 100);
		us = ktime_us_delta(ktime_get(), t);
		sum += us;
		if(us > h2w.sleep50_max)
			h2w.sleep50_max = us;
	}
	h2w.sleep50_avg = div_u64(sum, 8);
	{
		ktime_t t = ktime_get();

		usleep_range(1000, 1100);
		h2w.sleep1000_avg = ktime_us_delta(ktime_get(), t);
	}
	pr_info("t4nand: usleep_range(50,100) takes avg %u max %u us, usleep_range(1000,1100) %u us%s\n",
		h2w.sleep50_avg, h2w.sleep50_max, h2w.sleep1000_avg,
		h2w.sleep50_avg > 2000 ? "  <-- NOT high-res: every sleep costs a jiffy" : "");
}

static struct h2fmi_chip_info h2fmi_chip_info[] = {
    /* A4 */
	// Micron
	{ 0x4604682c, 4096, 256, 4096, 224, 12, 0, 7, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 15 } },
	{ 0x4b04882c, 4096, 256, 8192, 448, 24, 0, 7, 1, 0, { 20, 10, 7, 20, 10, 7, 16, 15 } },
	{ 0xc605882c, 8192, 256, 4096, 224, 224, 0, 7, 2, 0, { 20, 10, 7, 20, 10, 7, 16, 15 } },
	{ 0xcb05a82c, 8192, 256, 8192, 448, 24, 0, 7, 2, 0, { 20, 10, 7, 20, 10, 7, 16, 15 } },

	// SanDisk
	{ 0x82942d45, 4096, 256, 8192, 640, 8, 0, 9, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },
	{ 0x32944845, 4096, 128, 8192, 448, 8, 0, 9, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },
	{ 0x82944d45, 4096, 256, 8192, 640, 8, 0, 9, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },
	{ 0x32956845, 8192, 128, 8192, 448, 8, 0, 9, 2, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },
	{ 0x3295de45, 8192, 128, 8192, 376, 8, 0, 9, 2, 0, { 25, 12, 10, 25, 12, 10, 20, 30 } },

	// Toshiba
	{ 0x3294d798, 4148, 128, 8192, 376, 8, 0, 1, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },
	{ 0x3295de98, 8296, 128, 8192, 376, 8, 0, 1, 2, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },
	{ 0x3294e798, 4100, 128, 8192, 448, 16, 0, 1, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },
	{ 0x3295ee98, 8200, 128, 8192, 448, 24, 0, 1, 2, 0, { 25, 12, 10, 25, 12, 10, 20, 25 } },

	// Hynix
	{ 0xb614d5ad, 4096, 128, 4096, 128, 4, 0, 3, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 15 } },
	{ 0x2594d7ad, 8192, 128, 4096, 224, 12, 0, 3, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 15 } },
	{ 0x9a94d7ad, 2048, 256, 8192, 448, 24, 0, 8, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 15 } },
	{ 0x9a95dead, 4096, 256, 8192, 448, 24, 0, 8, 2, 0, { 25, 12, 10, 25, 12, 10, 20, 15 } },

	// Samsung
	{ 0x7294d7ec, 4152, 128, 8192, 436, 12, 0, 8, 1, 0, { 30, 15, 10, 30, 15, 10, 25, 15 } },
	{ 0x7a94d7ec, 4152, 128, 8192, 640, 16, 0, 8, 1, 0, { 25, 12, 10, 25, 12, 10, 20, 15 } },
	{ 0x29d5d7ec, 8192, 128, 4096, 218, 8, 0, 2, 2, 0, { 30, 15, 10, 30, 15, 10, 20, 15 } },
	{ 0x72d5deec, 8304, 128, 8192, 436, 12, 0, 8, 2, 0, { 30, 15, 10, 30, 15, 10, 25, 15 } },
	{ 0x7ad5deec, 8304, 128, 8192, 640, 16, 0, 8, 2, 0, { 25, 12, 10, 25, 12, 10, 20, 15 } },
};

static uint32_t h2fmi_hash_table[256];

enum h2fmi_status
{
	H2FMI_IDLE=0,
	H2FMI_READ,
	H2FMI_WRITE,
	H2FMI_ERASE
};

enum h2fmi_read_state
{
	H2FMI_READ_BEGIN=0,
	H2FMI_READ_1,
	H2FMI_READ_2,
	H2FMI_READ_3,
	H2FMI_READ_4,
	H2FMI_READ_COMPLETE
};

enum h2fmi_write_state
{
	H2FMI_WRITE_BEGIN=0,
	H2FMI_WRITE_1,
	H2FMI_WRITE_2,
	H2FMI_WRITE_3,
	H2FMI_WRITE_4,
	H2FMI_WRITE_5,
	H2FMI_WRITE_COMPLETE
};

enum h2fmi_write_mode
{
	H2FMI_WRITE_NORMAL=0,
	H2FMI_WRITE_MODE_1,
	H2FMI_WRITE_MODE_2,
	H2FMI_WRITE_MODE_3,
	H2FMI_WRITE_MODE_4,
	H2FMI_WRITE_MODE_5,
};

struct h2fmi_transaction
{
	size_t count;

	u16 *chips;
	u32 *pages;

	struct scatterlist *sg_data, *sg_oob;
	int sg_num_data, sg_num_oob;

	/* 2026-12-06: CDMA takes sg_phys() with no cache maintenance; map the
	 * lists around each transfer (stale/zero cache lines corrupted reads). */
	int dma_mapped;
	enum dma_data_direction dma_dir;

	u8 *eccres;
	u8 *eccbuf;

	size_t num_failed;
	size_t num_ecc;
	size_t num_empty;

	size_t curr;
	int result;

	unsigned chip_mask;

	unsigned busy: 1;
	unsigned new_chip: 1;

	enum h2fmi_write_mode write_mode;
};

struct h2fmi_geometry
{
	uint16_t num_ce;
	uint16_t blocks_per_ce;
	uint32_t pages_per_ce;
	uint16_t pages_per_block;
	uint32_t block_address_space;
	uint16_t bytes_per_page;
	uint16_t ecc_steps;
	uint16_t bytes_per_spare;
	uint16_t banks_per_ce_vfl;
	uint16_t banks_per_ce;
	uint16_t blocks_per_bank;
	uint16_t bank_address_space;
	uint16_t total_block_space;

	int chip_shift, page_shift;
	int pagemask, pageoffmask;

	uint64_t chip_size;

	u32 oob_size, oob_alloc_size, oobsize;
};

struct h2fmi_timing_setup
{
	uint64_t freq;
	uint32_t c;
	uint32_t d;
	uint32_t e;
	uint32_t f;
	uint32_t g;
	uint32_t h;
	uint32_t i;
	uint32_t j;
	uint32_t k;
	uint32_t l;
	uint32_t m;
	uint32_t n;
	uint32_t o;
	uint32_t p;
	uint32_t q;
	uint32_t r;
};

struct h2fmi_state
{
	struct platform_device *dev;
	struct h2fmi_platform_data *pdata;

	struct apple_nand nand;

	struct h2fmi_chip_info *chip_info;

	struct h2fmi_geometry geo;
	struct cdma_aes aes;

	enum h2fmi_status state;
	enum h2fmi_read_state read_state;
	enum h2fmi_write_state write_state;
	struct h2fmi_transaction transaction;

	struct mutex lock;

	void *__iomem base_regs;
	void *__iomem flash_regs;
	void *__iomem ecc_regs;

	dma_addr_t base_dma, flash_dma, ecc_dma;

	int gate, gate_bch;

	int irq;

	uint32_t read_buf;
	int read_buf_left;

	int num_chips;
	unsigned int bitmap;
	int chip_map[H2FMI_MAX_CHIPS];
	u8 *bbt[H2FMI_MAX_CHIPS];

	uint32_t timing;

	int ecc_step_shift;

	unsigned whitening_disabled: 1;

	u32 page_fmt;
	u32 ecc_fmt;
	uint8_t ecc_bits;
	uint8_t ecc_tag;

	/* 2026-12-14: a program left in tPROG by h2fmi_write_one(async): WP still
	 * off, CE still selected.  Finished (status read, WP on) under the lock by
	 * the next operation on this bus or by h2fmi_nand_drain(). */
	unsigned pending: 1;
	unsigned nand_async: 1;	/* h2fmi_nand_write_async() -> h2fmi_write_one(async) */
	u16 pend_chip;
	u32 pend_page;
	int async_err;		/* first failure of a finished async program, until drained */
};

static struct h2fmi_chip_info *h2fmi_find_chip_info(uint8_t _id[8])
{
	int i;
	for(i = 0; i < ARRAY_SIZE(h2fmi_chip_info); i++)
	{
		if(memcmp(_id, &h2fmi_chip_info[i].id,
					sizeof(h2fmi_chip_info[i].id)) == 0)
			return &h2fmi_chip_info[i];
	}

	return NULL;
}

static inline void h2fmi_set_timing_mode(struct h2fmi_state *_state, int _en)
{
	u32 val = readl(_state->flash_regs + H2FMI_TIMING)
		&~ (1 << 21);

	if(_en)
		val |= (1 << 21);

	writel(val, _state->flash_regs + H2FMI_TIMING);
}

static inline void h2fmi_reset_timing(struct h2fmi_state *_state)
{
	writel(_state->timing, _state->flash_regs + H2FMI_TIMING);
}

static void h2fmi_clear_interrupt(struct h2fmi_state *_state)
{
	writel(0, _state->flash_regs + H2FMI_UNK440);
	writel(0, _state->base_regs + H2FMI_CREQ);
	writel(0x31FFFF, _state->flash_regs + H2FMI_NSTS);
	writel(0xF, _state->base_regs + H2FMI_CSTS);
}

static void h2fmi_reset(struct h2fmi_state *_state)
{
	t4_gate_reset(_state->gate);

	writel(6, _state->base_regs + H2FMI_CCMD);
	writel(1, _state->flash_regs + H2FMI_RESET);
	writel(_state->timing, _state->flash_regs + H2FMI_TIMING);

	_state->read_buf_left = 0;
}

static void h2fmi_init(struct h2fmi_state *_state)
{
	_state->timing = 0xFFFFF;
	writel(_state->timing, _state->flash_regs + H2FMI_TIMING);

	h2fmi_reset(_state);
}

static inline void h2fmi_enable_chip(struct h2fmi_state *_state, int _chip)
{
	writel(readl(_state->flash_regs + H2FMI_CHIP_MASK) | (1 << _chip),
			_state->flash_regs + H2FMI_CHIP_MASK);
}

static inline void h2fmi_disable_chip(struct h2fmi_state *_state, int _chip)
{
	writel(readl(_state->flash_regs + H2FMI_CHIP_MASK) &~ (1 << _chip),
			_state->flash_regs + H2FMI_CHIP_MASK);
}

static inline void h2fmi_disable_bus(struct h2fmi_state *_state)
{
	writel(0, _state->flash_regs + H2FMI_CHIP_MASK);
}

static int h2fmi_wait(struct h2fmi_state *_state, void *__iomem _reg,
		uint32_t _mask, uint32_t _val)
{
	int i;

	/* 2026-12-12 (mainline): short spin, then sleep in hrtimer steps.
	 * The 5000 x udelay(1) spin burnt the CPU through every tPROG (1-2 ms):
	 * t4ftl's worker used ~70% CPU at <1 MB/s. */
	for(i = 0; i < 20 && ((readl(_reg) & _mask) != _val); i++)
		udelay(1);
	if(i == 20)
	{
		unsigned long end = jiffies + msecs_to_jiffies(200);

		while((readl(_reg) & _mask) != _val)
		{
			if(time_after(jiffies, end))
				return -ETIMEDOUT;
			usleep_range(30, 60);
		}
	}

	writel(_val, _reg);
	return 0;
}

static int h2fmi_reset_this(struct h2fmi_state *_state)
{
	writel(NAND_CMD_RESET, _state->flash_regs + H2FMI_NCMD);
	writel(1, _state->flash_regs + H2FMI_NREQ);

	return h2fmi_wait(_state, _state->flash_regs + H2FMI_NSTS, 1, 1);
}

static int h2fmi_reset_chip(struct h2fmi_state *_state, int _chip)
{
	int ret;
	h2fmi_enable_chip(_state, _chip);
	ret = h2fmi_reset_this(_state);
	h2fmi_disable_chip(_state, _chip);
	return ret;
}

static int h2fmi_reset_all(struct h2fmi_state *_state)
{
	int ret;
	int i;

	for(i = 0; i < H2FMI_MAX_CHIPS; i++)
	{
		ret = h2fmi_reset_chip(_state, i);
		if(ret)
			return ret;
	}
	
	msleep(50);
	return ret;
}

static inline int h2fmi_wait_req(struct h2fmi_state *_state, u32 _bits)
{
	writel(_bits, _state->flash_regs + H2FMI_NREQ);
	return h2fmi_wait(_state, _state->flash_regs + H2FMI_NSTS, _bits, _bits);
}

static inline void h2fmi_wait_req_clear(struct h2fmi_state *_state)
{
	writel(0, _state->flash_regs + H2FMI_NREQ);
}

static inline int h2fmi_send_cmd(struct h2fmi_state *_state, u32 _cmd, u32 _mask)
{
	writel(_cmd, _state->flash_regs + H2FMI_NCMD);
	if(!_mask)
		return 0;

	return h2fmi_wait_req(_state, _mask);
}

static void h2fmi_set_address(struct h2fmi_state *_state, uint32_t _addr)
{
	writel((_addr >> 16) & 0xFF, _state->flash_regs + H2FMI_ADDR1);
	writel(((_addr & 0xFF) << 16) | ((_addr >> 8) << 24), _state->flash_regs + H2FMI_ADDR0);
	writel(4, _state->flash_regs + H2FMI_ADDRMODE);
}

static void h2fmi_set_block_address(struct h2fmi_state *_state, uint32_t _addr)
{
	writel(_addr & 0xFFFFFF, _state->flash_regs + H2FMI_ADDR0);
	writel(2, _state->flash_regs + H2FMI_ADDRMODE);
}

static int h2fmi_readid(struct h2fmi_state *_state, int _id)
{
	int ret;
	writel(NAND_CMD_READID, _state->flash_regs + H2FMI_NCMD);
	writel(_id, _state->flash_regs + H2FMI_ADDR0);
	writel(0, _state->flash_regs + H2FMI_ADDRMODE);
	writel(9, _state->flash_regs + H2FMI_NREQ);

	ret = h2fmi_wait(_state, _state->flash_regs + H2FMI_NSTS, 9, 9);
	if(ret)
		return ret;

	writel(0x801, _state->base_regs + H2FMI_PAGEFMT);
	writel(3, _state->base_regs + H2FMI_CCMD);
	ret = h2fmi_wait(_state, _state->base_regs + H2FMI_CSTS, 2, 2);
	return ret;
}

static void h2fmi_read(struct h2fmi_state *_state, void *_buff, size_t _sz)
{
	uint32_t *u32b;
	uint8_t *u8b;
	int u32amt;
	int i;
	int left = _sz;

	if(_state->read_buf_left)
	{
		uint32_t amt = min(_sz, (size_t)_state->read_buf_left);
		memcpy(_buff, &_state->read_buf, amt);
		_state->read_buf >>= (8*amt);

		_state->read_buf_left -= amt;
		_buff += amt;
		left -= amt;
	}

	if(!left)
		return;

	u32b = _buff;
	u32amt = left >> 2;
	left -= u32amt*sizeof(u32);

	for(i = 0; i < u32amt; i++)
		u32b[i] = readl(_state->base_regs + H2FMI_DATA0);

	if(!left)
		return;

	u8b = _buff + (sizeof(u32)*u32amt);
	_state->read_buf = readl(_state->base_regs + H2FMI_DATA0);
	_state->read_buf_left = 4-left;
	memcpy(u8b, &_state->read_buf, left);
	_state->read_buf >>= left*8;

	return;
}

static void h2fmi_write(struct h2fmi_state *_state, const void *_buffer, size_t _sz)
{
	const u8 *u8b;
	const uint32_t *u32b = _buffer;
	int u32amt = _sz >> 2;
	int i;
	u32 left;

	_sz -= (u32amt * sizeof(u32));

	for(i = 0; i < u32amt; i++)
		writel(u32b, _state->base_regs + H2FMI_DATA0);

	if(!_sz)
		return;
	
	u8b = _buffer + (sizeof(u32)*u32amt);
	left = 0;
	for(i = 0; i < _sz; i++)
		left |= (u8b[i] << (i*8));
	writel(left, _state->base_regs + H2FMI_DATA0);
}

static inline void h2fmi_clear_ecc_sts(struct h2fmi_state *_state)
{
	writel(0x1a8, _state->ecc_regs + H2FMI_ECCSTS);
}

static inline void h2fmi_clear_ecc_buf(struct h2fmi_state *_state)
{
	writel(1, _state->ecc_regs + H2FMI_ECCBUF);
	h2fmi_clear_ecc_sts(_state);
}

static void h2fmi_set_format(struct h2fmi_state *_state, u32 _bits)
{
	writel(_state->ecc_fmt, _state->base_regs + H2FMI_ECCFMT);
	writel(_state->page_fmt, _state->base_regs + H2FMI_PAGEFMT);
	writel(((_bits & 0x1f) << 8) | 0x20000, _state->ecc_regs + H2FMI_ECCCFG);
}

static int h2fmi_check_ecc(struct h2fmi_state *_state)
{
	int num_empty = 0;
	int num_failed = 0;
	int len = _state->geo.ecc_steps;
	int i;
	u8 *eptr = _state->transaction.eccbuf
		+ (_state->transaction.curr * _state->geo.ecc_steps);

	int eccsts = readl(_state->ecc_regs + H2FMI_ECCSTS);
	writel(eccsts, _state->ecc_regs + H2FMI_ECCSTS);

	//dev_info(&_state->dev->dev, "ecc-sts: 0x%08x.\n", eccsts);

	if(_state->transaction.eccres)
		_state->transaction.eccres
			[_state->transaction.curr] = (eccsts >> 16) & 0x1f;

	for(i = 0; i < len; i++)
	{
		u32 buf = readl(_state->ecc_regs + H2FMI_ECCBUF);
		u8 val;
		
		if(buf & 2)
		{
			val = 0xFE;
			num_empty++;
		}
		else if(buf & 4)
		{
			val = 0xFF;
			num_failed++;
		}
		else if(buf & 1)
			val = 0xFF;
		else
			val = (buf >> 16) & 0x1F;

		if(_state->transaction.eccbuf)
			eptr[i] = val;
	}

	writel(readl(_state->base_regs + H2FMI_CCMD) &~ (1 << 7),
			_state->base_regs + H2FMI_CCMD);

	if(num_empty == len)
	{
		_state->transaction.num_empty++;
		return 1;
	}

	if(num_failed == len)
	{
		_state->transaction.num_failed++;
		return -EIO;
	}

	if(eccsts & 8)
	{
		_state->transaction.num_ecc++;
		return -EUCLEAN;
	}

	return 0;
}

static int h2fmi_prepare(struct h2fmi_state *_state, u8 _a, u8 _b)
{
	int ret;

	writel(readl(_state->flash_regs + H2FMI_TIMING) &~ 0x100000,
			_state->flash_regs + H2FMI_TIMING);
	writel(_a | (_b << 8), _state->flash_regs + H2FMI_UNK44C);

	ret = h2fmi_send_cmd(_state, NAND_CMD_STATUS, 0x1);
	if(ret)
		return ret;

	h2fmi_clear_interrupt(_state);

	writel(0, _state->flash_regs + H2FMI_UNKREG8);
	writel(0x50, _state->flash_regs + H2FMI_NREQ);

	return 0;
}

static int h2fmi_setup_transfer(struct h2fmi_state *_state)
{
	if(_state->state != H2FMI_READ)
	{
		h2fmi_set_format(_state, _state->ecc_bits+1);
		h2fmi_clear_ecc_sts(_state);
	}
	else
		h2fmi_set_format(_state, 0xF);

	return 0;
}

static int h2fmi_prepare_transfer(struct h2fmi_state *_state)
{
	int ret = h2fmi_prepare(_state, 0x40, 0x40);
	if(ret)
		return ret;
	
	writel(0x20, _state->flash_regs + H2FMI_UNK440);
	writel(0x100, _state->base_regs + H2FMI_CREQ);
	return 0;
}

static int h2fmi_transfer_ready(struct h2fmi_state *_state)
{
	if(readl(_state->base_regs + H2FMI_CSTS) & 0x100)
		return 1;
	else
	{
		//if(timer_get_system_microtime() - _fmi->last_action_time > _fmi->time_interval)
		//	return -ETIMEDOUT;

		return 0;
	}
}

static irqreturn_t __maybe_unused h2fmi_irq_handler(int _irq, void *_dev)
{
	struct h2fmi_state *state = _dev;
	dev_info(&state->dev->dev, "irq!\n");
	return IRQ_HANDLED;
}

static u8 h2fmi_calculate_ecc_bits(struct h2fmi_state *_state)
{
	uint32_t ecc_block_size = (_state->geo.bytes_per_spare - _state->geo.oob_size)
		/ (_state->geo.bytes_per_page >> _state->ecc_step_shift);
	static uint8_t some_array[] = { 0x35, 0x1E, 0x33, 0x1D, 0x2C, 0x19, 0x1C, 0x10, 0x1B, 0xF };

	int i;
	for(i = 0; i < sizeof(some_array)/sizeof(uint8_t); i += 2)
	{
		if(ecc_block_size >= some_array[i])
			return some_array[i+1];
	}

	dev_err(&_state->dev->dev, "calculating ecc bits failed (0x%08x, 0x%08x, 0x%08x) -> 0x%08x.\r\n",
			_state->geo.bytes_per_spare, _state->geo.oob_size, _state->geo.bytes_per_page, ecc_block_size);
	return 0;
}

static inline u32 h2fmi_round_down(u32 _a, u32 _b)
{
	u32 ret = (_b+_a-1)/_a;

	if(ret == 0)
		return 0;

	return ret - 1;
}

static int h2fmi_setup_timing(struct h2fmi_timing_setup *_timing, u8 *_buffer)
{
	u32 some_time, lr, r4, r3;

	int64_t smth = div64_s64(div64_s64(1000000000L, div64_s64((int64_t)_timing->freq, 1000)), 1000);
	uint8_t r1 = (uint8_t)(_timing->q + _timing->g);

	uint32_t var_28 = h2fmi_round_down(smth, _timing->q + _timing->g);

	uint32_t var_2C;
	if(_timing->p <= var_28 * smth)
		var_2C = 0;
	else
		var_2C = _timing->p - (var_28 * smth);

	_buffer[0] = h2fmi_round_down(smth, _timing->k + _timing->g);

	some_time = (_buffer[0] + 1) * smth;

	r3 = _timing->m + _timing->h + _timing->g;
	r1 = max(_timing->j, r3);
	
	lr = (some_time < r1)? r1 - some_time: 0;
	r4 = (some_time < r3)? r1 - some_time: 0;

	_buffer[1] = h2fmi_round_down(smth, max(_timing->l + _timing->f, lr));
	_buffer[2] = div64_s64((div64_s64((smth + r4 - 1), smth) * smth), smth);
	_buffer[3] = var_28;
	_buffer[4] = h2fmi_round_down(smth, max(_timing->f + _timing->r, var_2C));

	//_buffer[2] = 2; // TODO: This is a hack because the above calculation is somehow broken.
	return 0;
}

static void h2fmi_aes_gen_iv(void *_param, u32 _segment, u32 *_iv)
{
	struct h2fmi_state *state = _param;
	u32 val = state->transaction.pages[state->transaction.curr];
	int i;

	for(i = 0; i < 4; i++)
	{
		if(val & 1)
			val = (val >> 1) ^ 0x80000061;	/* was 0x80000001: wrong first 16 B on odd pages (BTOC), 2026-12-06 */
		else
			val >>= 1;

		_iv[i] = val;
	}
}

static u32 h2fmi_aes_key[] = {
	0xAB42A792,
	0xBF69C908,
	0x12946C00,
	0xA579CCD3,
};

static int h2fmi_default_aes(struct h2fmi_state *_state, struct cdma_aes *_aes, int _decrypt)
{
	_aes->data_size = _state->geo.bytes_per_page;
	_aes->iv_param = (void*)_state;
	_aes->gen_iv = h2fmi_aes_gen_iv;
	_aes->key = h2fmi_aes_key;
	_aes->decrypt = _decrypt;
	_aes->type = CDMA_AES_128;
	return 0;
}

static void h2fmi_setup_aes(struct h2fmi_state *_state, int _enabled, int _encrypt)
{
	if(_enabled)
	{
		// TODO: FTL override.
		h2fmi_default_aes(_state, &_state->aes, !_encrypt);
		cdma_aes(_state->pdata->dma0, &_state->aes);
	}
	else
		cdma_aes(_state->pdata->dma0, NULL);
}

static int h2fmi_is_block_bad(struct h2fmi_state *_state, int _ce,
		int _block)
{
	int bb = _block >> 3;
	int bi = _block & 0x7;

	if(!_state->bbt[_ce])
		return -ENOENT;

	return (_state->bbt[_ce][bb] & (1 << bi)) ? 1 : 0;
}

static void h2fmi_mark_block_bad(struct h2fmi_state *_state, int _ce,
		int _block)
{
	int bb = _block >> 3;
	int bi = _block & 0x7;

	if(_state->bbt[_ce])
		_state->bbt[_ce][bb] |= (1 << bi);
}

static void h2fmi_dma_unmap(struct h2fmi_state *_state)
{
	if(!_state->transaction.dma_mapped)
		return;
	if(_state->transaction.sg_num_data)
		dma_unmap_sg(&_state->dev->dev, _state->transaction.sg_data,
			     _state->transaction.sg_num_data, _state->transaction.dma_dir);
	if(_state->transaction.sg_num_oob)
		dma_unmap_sg(&_state->dev->dev, _state->transaction.sg_oob,
			     _state->transaction.sg_num_oob, _state->transaction.dma_dir);
	_state->transaction.dma_mapped = 0;
}

static int h2fmi_rw_large_page(struct h2fmi_state *_state)
{
	int ret;

	cdma_dir_t dir = (_state->state != H2FMI_READ) ? CDMA_FROM_MEM: CDMA_TO_MEM;

	_state->transaction.dma_dir = (_state->state != H2FMI_READ) ? DMA_TO_DEVICE : DMA_FROM_DEVICE;
	if(_state->transaction.sg_num_data)
		dma_map_sg(&_state->dev->dev, _state->transaction.sg_data,
			   _state->transaction.sg_num_data, _state->transaction.dma_dir);
	if(_state->transaction.sg_num_oob)
		dma_map_sg(&_state->dev->dev, _state->transaction.sg_oob,
			   _state->transaction.sg_num_oob, _state->transaction.dma_dir);
	_state->transaction.dma_mapped = 1;

	ret = cdma_begin(_state->pdata->dma0, dir,
			_state->transaction.sg_data, _state->transaction.sg_num_data,
			_state->geo.bytes_per_page*_state->transaction.count,
			_state->base_dma + H2FMI_DATA0, 4, 8, _state->pdata->pid0);
	if(ret)
		return ret;

	ret = cdma_begin(_state->pdata->dma1, dir,
			_state->transaction.sg_oob, _state->transaction.sg_num_oob,
			_state->geo.oob_size*_state->transaction.count,
			_state->base_dma + H2FMI_DATA1, 1, 1, _state->pdata->pid1);
	if(ret)
	{
		cdma_cancel(_state->pdata->dma0);
		return ret;
	}

	return 0;
}

static int h2fmi_read_complete(struct h2fmi_state *_state)
{
	h2fmi_clear_interrupt(_state);
	h2fmi_disable_bus(_state);
	return 0;
}

static int h2fmi_read_state_2(struct h2fmi_state *_state)
{
	int val = h2fmi_transfer_ready(_state);
	if(val < 0)
	{
		writel(0, _state->flash_regs + H2FMI_NREQ);
		h2fmi_disable_bus(_state);
		_state->transaction.result = -ETIMEDOUT;
		_state->read_state = H2FMI_READ_COMPLETE;
		return h2fmi_read_complete(_state);
	}
	else if(val)
	{
		h2fmi_clear_interrupt(_state);
		h2fmi_send_cmd(_state, NAND_CMD_READ0, 1);
		writel(2, _state->base_regs + H2FMI_CREQ);

		_state->read_state = H2FMI_READ_3;
		if(_state->transaction.curr == 0)
		{
			writel(3, _state->base_regs + H2FMI_CCMD);
			h2fmi_rw_large_page(_state);
			//_fmi->last_action_time = timer_get_system_microtime();
		}
		else
		{
			writel(0x82, _state->base_regs + H2FMI_CCMD);
			writel(0x3, _state->base_regs + H2FMI_CCMD);
			//_fmi->last_action_time = timer_get_system_microtime();
			h2fmi_check_ecc(_state);
		}
	}

	return 0;
}

static int h2fmi_read_state_4(struct h2fmi_state *_state)
{
	if(readl(_state->base_regs + H2FMI_UNK8) & 4)
	{
		/*if(timer_get_system_microtime() - _fmi->last_action_time > _fmi->stage_time_interval)
		{
			_fmi->current_status = 0;
			_fmi->failure_details.overall_status = 0x8000001F;
		}
		else*/
			return 0;
	}
	else
	{
		if(_state->transaction.curr < _state->transaction.count)
		{
			h2fmi_prepare_transfer(_state);
			//_fmi->last_action_time = timer_get_system_microtime();
			_state->read_state = H2FMI_READ_2;
			return h2fmi_read_state_2(_state);
		}
		else
			h2fmi_check_ecc(_state);
	}

	_state->read_state = H2FMI_READ_COMPLETE;
	return h2fmi_read_complete(_state);
}

static int h2fmi_read_state_1(struct h2fmi_state *_state)
{
	int reset_chip = 0;
	if(_state->transaction.new_chip)
	{
		_state->transaction.new_chip = 0;
		h2fmi_enable_chip(_state, _state->transaction.chips[_state->transaction.curr]);
		h2fmi_set_address(_state, _state->transaction.pages[_state->transaction.curr]);
		h2fmi_send_cmd(_state, NAND_CMD_READSTART << 8, 0xb);
	}
	else
		reset_chip = (_state->transaction.curr >= _state->transaction.count)? 0: 1;

	if(_state->transaction.curr + 1 < _state->transaction.count)
	{
		if(_state->transaction.chips[_state->transaction.curr+1]
				== _state->transaction.chips[_state->transaction.curr])
		{
			_state->transaction.new_chip = 1;
		}
		else
		{
			// It's a different chip, so we can set it up now,
			// and then next stage_1, we won't have to do it!
			_state->transaction.new_chip = 0;
			reset_chip = 1;

			h2fmi_enable_chip(_state, _state->transaction.chips[_state->transaction.curr+1]);
			h2fmi_set_address(_state, _state->transaction.pages[_state->transaction.curr+1]);
			h2fmi_send_cmd(_state, NAND_CMD_READSTART << 8, 0xb);
		}
	}

	if(reset_chip)
		h2fmi_enable_chip(_state, _state->transaction.chips[_state->transaction.curr]);

	writel(0x100000, _state->base_regs + H2FMI_CREQ);
	_state->read_state = H2FMI_READ_4;
	//_fmi->last_action_time = timer_get_system_microtime();
	return h2fmi_read_state_4(_state);
}

static int h2fmi_read_state_3(struct h2fmi_state *_state)
{
	if((readl(_state->base_regs + H2FMI_CSTS) & 2) == 0)
	{
		/*if(timer_get_system_microtime() - _fmi->last_action_time > _fmi->time_interval)
		{
			_fmi->current_status = 0;
			_fmi->failure_details.overall_status = ETIMEDOUT;
			_fmi->state.read_state = H2FMI_READ_DONE;
			return h2fmi_read_complete_handler(_fmi);
		}*/
	}
	else
	{
		writel(0, _state->base_regs + H2FMI_CREQ);
		_state->transaction.curr++;
		_state->read_state = H2FMI_READ_1;
		return h2fmi_read_state_1(_state);
	}

	return 0;
}

static int h2fmi_read_begin(struct h2fmi_state *_state)
{
	_state->transaction.curr = 0;
	_state->transaction.new_chip = 1;
	_state->transaction.busy = 1;

	h2fmi_setup_transfer(_state);

	_state->read_state = H2FMI_READ_1;
	return h2fmi_read_state_1(_state);
}

static int h2fmi_read_state_machine(struct h2fmi_state *_state)
{
	static int (*fns[])(struct h2fmi_state*) = {
		h2fmi_read_begin,
		h2fmi_read_state_1,
		h2fmi_read_state_2,
		h2fmi_read_state_3,
		h2fmi_read_state_4,
		h2fmi_read_complete,
	};

	if(_state->state != H2FMI_READ)
	{
		dev_err(&_state->dev->dev, "read_state_machine called whilst not reading!\n");
		return -EINVAL;
	}

	if(_state->read_state > ARRAY_SIZE(fns))
	{
		dev_err(&_state->dev->dev, "invalid read state %d.\n", _state->read_state);
		return -EINVAL;
	}

	return fns[_state->read_state](_state);
}

/*
 * read_wait >= 1: run the read state machine, but when a pass makes no
 * progress (the controller is still in tR, moving the page, or in ECC) spin
 * only briefly, then sleep.  The state functions have no side effects on a
 * pass without progress (they only read CSTS / UNK8), so calling them later
 * is the same as calling them often.  1 = gave up after 2 s.
 */
static int h2fmi_read_poll(struct h2fmi_state *_state)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(2000);
	ktime_t since = ktime_get();
	int dma_waited = 0;

	while(_state->read_state != H2FMI_READ_COMPLETE)
	{
		enum h2fmi_read_state st = _state->read_state;
		size_t curr = _state->transaction.curr;

		h2fmi_read_state_machine(_state);
		if(_state->read_state != st || _state->transaction.curr != curr)
		{
			since = ktime_get();
			continue;
		}

		if(time_after(jiffies, deadline))
		{
			dev_err(&_state->dev->dev, "read chip %u page %u: stuck in state %d (CSTS %#x UNK8 %#x NSTS %#x)\n",
				_state->transaction.chips[min(curr, _state->transaction.count - 1)],
				_state->transaction.pages[min(curr, _state->transaction.count - 1)], st,
				readl(_state->base_regs + H2FMI_CSTS), readl(_state->base_regs + H2FMI_UNK8),
				readl(_state->flash_regs + H2FMI_NSTS));
			h2st.timeouts++;
			writel(0, _state->flash_regs + H2FMI_NREQ);
			_state->read_state = H2FMI_READ_COMPLETE;
			h2fmi_read_complete(_state);
			return 1;
		}

		/* the last page is moving: its data channel's IRQ marks the end */
		if(read_wait >= 2 && st == H2FMI_READ_3 && !dma_waited && _state->transaction.busy
				&& _state->transaction.sg_num_data
				&& _state->transaction.curr + 1 == _state->transaction.count)
		{
			dma_waited = 1;
			if(cdma_wait_peek(_state->pdata->dma0, msecs_to_jiffies(100)))
				h2st.dma_irq_to++;
			else
				h2st.dma_irq++;
			continue;
		}

		if(ktime_us_delta(ktime_get(), since) < read_spin_us)
		{
			h2st.polls++;
			cpu_relax();
			continue;
		}
		h2st.sleeps++;
		usleep_range(read_sleep_us, 2 * read_sleep_us);
	}
	return 0;
}

static int h2fmi_finish_locked(struct h2fmi_state *_state);

// TODO: convert to scatterlist
static int h2fmi_read_pages(struct h2fmi_state *_state, int _count,
		u16 *_ces, u32 *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob,
		u8 *_eccres, u8 *_eccbuf)
{
	int i, j, stuck = 0;
	ktime_t t0;

	if(_state->state != H2FMI_IDLE)
		return -EBUSY;

	memset(&_state->transaction, 0, sizeof(_state->transaction));

	_state->transaction.count = _count;
	_state->transaction.chips = _ces;
	_state->transaction.pages = _pages;

	_state->transaction.sg_data = _sg_data;
	_state->transaction.sg_num_data = _sg_num_data;

	_state->transaction.sg_oob = _sg_oob;
	_state->transaction.sg_num_oob = _sg_num_oob;

	_state->transaction.eccres = _eccres;
	_state->transaction.eccbuf = _eccbuf;

	mutex_lock(&_state->lock);
	t0 = ktime_get();
	if(_state->pending)
	{
		h2w.finish_on_entry++;
		h2fmi_finish_locked(_state);	/* a failure stays in async_err for the drain */
	}
	_state->state = H2FMI_READ;
	_state->read_state = H2FMI_READ_BEGIN;

	h2fmi_reset(_state);
	h2fmi_clear_ecc_buf(_state);

	if(!read_wait)
		while(_state->read_state != H2FMI_READ_COMPLETE)
			h2fmi_read_state_machine(_state);
	else
		stuck = h2fmi_read_poll(_state);

	if(_state->transaction.busy)
	{
		if(cdma_wait(_state->pdata->dma0)
				|| cdma_wait(_state->pdata->dma1))
		{
			dev_err(&_state->dev->dev, "failed to wait for DMA completion.\n");
			_state->transaction.result = -ETIMEDOUT;
		}
		else
			_state->transaction.result = 0;
	}
	if(stuck)
		_state->transaction.result = -ETIMEDOUT;

	cdma_cancel(_state->pdata->dma0);
	cdma_cancel(_state->pdata->dma1);
	h2fmi_dma_unmap(_state);

	_state->state = H2FMI_IDLE;
	{
		u64 ns = ktime_to_ns(ktime_sub(ktime_get(), t0));

		h2st.reads++;
		h2st.ns += ns;
		if(div_u64(ns, 1000) > h2st.max_us)
			h2st.max_us = div_u64(ns, 1000);
	}
	mutex_unlock(&_state->lock);
	h2fmi_clear_interrupt(_state);

	// metadata whitening
	{
		struct scatterlist *sg = _state->transaction.sg_oob;
		int count = _state->transaction.sg_num_oob;
		size_t sg_off = 0;

		for(i = 0; i < _count; i++)
		{
			u8 *sg_ptr, *ptr;
			u32 *p;

			if(!count || !sg)
			{
				printk(KERN_WARNING "h2fmi: not enough SGs for metadata!\n");
				break;
			}

			sg_ptr = sg_virt(sg);
			ptr = sg_ptr + sg_off;
			p = (u32*)ptr;

			if(!sg_ptr)
			{
				if(!i)
					break;
				
				panic("Not enough SGs for metadata! Not caught earlier!\n");
			}

			if(sg->length - sg_off < _state->geo.oob_alloc_size)
				panic("SG too small for metadata whitening. %d-%d.\n", sg->length, sg_off);

			/* 2026-12-06: words 0..2 each with its own table entry (openiBoot,
			 * verified on n92: VFL ctx type 0x80); was p[i] x4 = garbage */
			if(!_state->whitening_disabled)
				for(j = 0; j < 3; j++)
					p[j] ^= h2fmi_hash_table[(j + _pages[i])
						% ARRAY_SIZE(h2fmi_hash_table)];
			
			for(j = _state->geo.oob_size; j < _state->geo.oob_alloc_size; j++)
				ptr[j] = 0xFF;

			sg_off += _state->geo.oob_alloc_size;
			if(sg_off >= sg->length)
			{
				if(count == 0)
					continue;

				sg = sg_next(sg);
				sg_off = 0;
				count--;
			}
		}
	}

	if(_state->transaction.result)
		return _state->transaction.result;

	if(_state->transaction.num_failed)
		return -EIO;

	if(_state->transaction.num_ecc)
		return -EUCLEAN;

	if(_state->transaction.num_empty)
		return -ENOENT;

	return 0;
}

static int h2fmi_write_prepare_ce(struct h2fmi_state *_state)
{
	int ret;

	u16 chip = _state->transaction.chips[_state->transaction.curr];
	if(!(_state->transaction.chip_mask & (1 << chip))) // chip is unused
		return -EBUSY;

	ret = h2fmi_prepare_transfer(_state);
	if(ret)
		return ret;

	_state->transaction.chip_mask &=~ (1 << chip);
	return 0;
}

static int h2fmi_write_ready(struct h2fmi_state *_state)
{
	int ret = h2fmi_transfer_ready(_state);
	if(ret)
		return ret;

	if(!(readl(_state->flash_regs + H2FMI_STATUS) & 0x80))
	{
		dev_err(&_state->dev->dev, "failed to ready CE for write.\n");
		return -EIO;
	}

	return 0;
}

static int h2fmi_erase_prepare(struct h2fmi_state *_state)
{
	int ret = h2fmi_prepare_transfer(_state);
	if(ret)
		return ret;

	while(1) // TODO: use the interrupts for this? : <
	{
		ret = h2fmi_write_ready(_state);
		if(ret == 0)
			continue;

		break;
	}

	return ret;
}

static inline int h2fmi_write_seqin(struct h2fmi_state *_state, int _page)
{
	h2fmi_set_address(_state, _page);

	return h2fmi_send_cmd(_state, NAND_CMD_SEQIN, 0x9);
}

static inline int h2fmi_write_pageprog(struct h2fmi_state *_state)
{
	return h2fmi_send_cmd(_state, NAND_CMD_PAGEPROG << 8, 0);
}

static void h2fmi_do_write_page(struct h2fmi_state *_state)
{
	_state->transaction.chip_mask |=
		(1 << _state->transaction.chips[_state->transaction.curr]);

	h2fmi_write_seqin(_state,
			_state->transaction.pages[_state->transaction.curr]);

	writel(2, _state->base_regs + H2FMI_CREQ);
	writel(5, _state->base_regs + H2FMI_CCMD);
	
	//_fmi->last_action_time = timer_get_system_microtime();

	h2fmi_write_pageprog(_state);
}

static int h2fmi_write_complete(struct h2fmi_state *_state)
{
	h2fmi_clear_interrupt(_state);
	h2fmi_disable_bus(_state);
	return 0;
}

static int h2fmi_write_state_4(struct h2fmi_state *_state)
{
	if(!_state->transaction.chip_mask)
	{
		h2fmi_disable_bus(_state);
		_state->write_state = H2FMI_WRITE_COMPLETE;
		return 0;
	}

	h2fmi_enable_chip(_state, ffs(_state->transaction.chip_mask)-1);

	/*if(write_setting == 4 || 5) ...*/

	// last action = ...
	_state->write_state = H2FMI_WRITE_5;
	return h2fmi_prepare_transfer(_state);
}

static int h2fmi_write_state_5(struct h2fmi_state *_state)
{
	int rdy = h2fmi_write_ready(_state);

	if(rdy <= 0)
	{
		if(!rdy)
			return 0;

		_state->transaction.result = rdy;
		_state->transaction.chip_mask &=~ (1 <<
				_state->transaction.chips[_state->transaction.curr]);
		_state->write_state = H2FMI_WRITE_5;
		return rdy;
	}
	else
	{
		h2fmi_clear_interrupt(_state);

		if(!(readl(_state->flash_regs + H2FMI_STATUS) & 1))
			_state->transaction.result = -EIO;

		writel(0, _state->flash_regs + H2FMI_NREQ);

		// TODO: some write_mode stuff.

		if(_state->transaction.new_chip)
			_state->transaction.new_chip = 0;
		else
		{
			_state->transaction.chip_mask &=~
				(1 << (ffs(_state->transaction.chip_mask)-1));
		}

		_state->transaction.curr++;
	}

	_state->write_state = H2FMI_WRITE_4;
	return h2fmi_write_state_4(_state);
}

static int h2fmi_write_state_2(struct h2fmi_state *_state)
{
	int rdy = h2fmi_write_ready(_state);

	if(rdy <= 0)
	{
		if(!rdy)
			return 0;

		_state->transaction.result = rdy;
		_state->transaction.chip_mask &=~ (1 <<
				_state->transaction.chips[_state->transaction.curr]);
		_state->write_state = H2FMI_WRITE_5;
		return rdy;
	}
	else
	{
		int val;

		h2fmi_clear_interrupt(_state);

		// TODO: write mode
		
		val = readl(_state->flash_regs + H2FMI_STATUS) & 1;
		writel(0, _state->flash_regs + H2FMI_NREQ);

		if(!val)
		{
			_state->write_state = H2FMI_WRITE_3;
			h2fmi_do_write_page(_state);
			return 0;
		}

		// TODO: store first chip with fail.
		_state->transaction.result = -EIO;
		_state->write_state = H2FMI_WRITE_4;
		return h2fmi_write_state_4(_state);
	}
}

static int h2fmi_write_state_3(struct h2fmi_state *_state)
{
	if(readl(_state->base_regs + H2FMI_CSTS) & 2)
	{
		h2fmi_clear_interrupt(_state);
		h2fmi_wait_req(_state, 2);

		_state->transaction.curr++;
		if(_state->transaction.curr >= _state->transaction.count)
		{
			_state->write_state = H2FMI_WRITE_4;
			return h2fmi_write_state_4(_state);
		}
		else
		{
			if(h2fmi_write_prepare_ce(_state) < 0)
				h2fmi_do_write_page(_state);
			else
			{
				_state->write_state = H2FMI_WRITE_2;
				// update last active time
				return 0;
			}
		}
	}
	else
	{
		/*uint64_t current_time = timer_get_system_microtime();
		if ((current_time - _fmi->last_action_time) > _fmi->time_interval) // _fmi->time_interval rename to _fmi->time_interval
		{
			_fmi->current_status = setting;
			_fmi->state.write_state = H2FMI_WRITE_4;
			return h2fmi_write_state_4_handler(_fmi);
		}*/
	}

	return 0;
}

static int h2fmi_write_state_1(struct h2fmi_state *_state)
{
	if(!h2fmi_write_prepare_ce(_state))
	{
		//_fmi->last_action_time = timer_get_system_microtime();
		_state->write_state = H2FMI_WRITE_2;
		return 0;
	}
	else
	{
		h2fmi_do_write_page(_state);
		_state->write_state = H2FMI_WRITE_3;
		return h2fmi_write_state_3(_state);
	}
}

static int h2fmi_write_begin(struct h2fmi_state *_state)
{
	_state->transaction.curr = 0;
	_state->transaction.busy = 1;
	_state->transaction.new_chip = 1;

	h2fmi_setup_transfer(_state);
	h2fmi_rw_large_page(_state);

	_state->write_state = H2FMI_WRITE_1;
	return h2fmi_write_state_1(_state);
}

static int h2fmi_write_state_machine(struct h2fmi_state *_state)
{
	static int (*fns[])(struct h2fmi_state*) = {
		h2fmi_write_begin,
		h2fmi_write_state_1,
		h2fmi_write_state_2,
		h2fmi_write_state_3,
		h2fmi_write_state_4,
		h2fmi_write_state_5,
		h2fmi_write_complete,
	};

	if(_state->state != H2FMI_READ)
	{
		dev_err(&_state->dev->dev, "write_state_machine called whilst not writeing!\n");
		return -EINVAL;
	}

	if(_state->write_state > ARRAY_SIZE(fns))
	{
		dev_err(&_state->dev->dev, "invalid write state %d.\n", _state->write_state);
		return -EINVAL;
	}

	return fns[_state->write_state](_state);
}


/*
 * Synchronous program / erase (2026-12-06, iPhone 4).  Sequence from Apple's
 * H2FMI driver in the iOS 6.1.3 IOP firmware (re-h2fmi/NOTES.md) on top of
 * this driver's working read helpers:
 *   WP off (TIMING bit 21) -> CE -> SEQIN 0x80 + address (NREQ 9) ->
 *   CREQ 2, CCMD 5, DMA from memory (data + whitened meta) -> NCMD 0x10<<8 ->
 *   CSTS bit 1 (in page register) -> NREQ 2 (PAGEPROG) -> READ STATUS until
 *   ready: bit 0 = fail, bit 7 = not write-protected.
 * Erase: CE -> row address (ADDRMODE 2) -> 0x60/0xD0 (NREQ 0xB) -> status.
 */
static int h2fmi_sync_status(struct h2fmi_state *_state)
{
	int ret, i, st;

	ret = h2fmi_prepare(_state, 0x40, 0x40);
	if(ret)
		return ret;
	writel(0x20, _state->flash_regs + H2FMI_UNK440);
	writel(0x100, _state->base_regs + H2FMI_CREQ);
	{
		/* <= 200 ms whatever the steps (prog 1-2 ms, erase ~2-10 ms): sleep, don't spin */
		unsigned long end = jiffies + msecs_to_jiffies(200) + 1;
		uint step = min_t(uint, status_sleep_us, 5000);	/* 0: poll, yielding only (no timer) */

		for(i = 0; ; i++)
		{
			h2w.prog_polls++;
			if(readl(_state->base_regs + H2FMI_CSTS) & 0x100)
				break;
			if(time_after(jiffies, end))	/* checked after a fresh CSTS read */
			{
				i = -1;
				break;
			}
			if(step)
				usleep_range(step, 2 * step);
			else
			{
				cpu_relax();
				cond_resched();
			}
		}
	}
	st = readl(_state->flash_regs + H2FMI_STATUS) & 0xff;
	writel(0, _state->flash_regs + H2FMI_NREQ);
	h2fmi_clear_interrupt(_state);
	if(i < 0)
		return -ETIMEDOUT;
	return st;
}

static int h2fmi_status_result(struct h2fmi_state *_state, int _st, const char *_what, u16 _chip, u32 _page)
{
	if(_st < 0)
	{
		dev_err(&_state->dev->dev, "%s chip %d page %u: status timeout %d\n", _what, _chip, _page, _st);
		return _st;
	}
	if(!(_st & 0x80))
	{
		dev_err(&_state->dev->dev, "%s chip %d page %u: write protected (status %#x)\n", _what, _chip, _page, _st);
		return -EROFS;
	}
	if(_st & 1)
	{
		dev_err(&_state->dev->dev, "%s chip %d page %u: FAILED (status %#x)\n", _what, _chip, _page, _st);
		return -EIO;
	}
	return 0;
}

/* lock held.  Finish a program left in tPROG: status, WP back on, bus off. */
static int h2fmi_finish_locked(struct h2fmi_state *_state)
{
	ktime_t t0;
	int st, ret;

	if(!_state->pending)
		return 0;
	t0 = ktime_get();
	_state->pending = 0;
	h2fmi_enable_chip(_state, _state->pend_chip);	/* still selected; harmless */
	st = h2fmi_sync_status(_state);
	ret = h2fmi_status_result(_state, st, "write", _state->pend_chip, _state->pend_page);
	h2fmi_reset_timing(_state);		/* write protect back on */
	h2fmi_disable_bus(_state);
	h2fmi_clear_interrupt(_state);
	h2acc_add(&h2w.prog, t0);
	h2w.async_finished++;
	if(ret)
	{
		h2w.async_fail++;
		if(!_state->async_err)
			_state->async_err = ret;
	}
	return ret;
}

/*
 * One page program.  _async: return as soon as the chip has the page and
 * PAGEPROG is issued (data DMA done, buffers free); the status is read later
 * (h2fmi_finish_locked).  Any earlier async program on this bus is finished
 * first; if it failed, nothing is written and its error is returned.
 */
static int h2fmi_write_one(struct h2fmi_state *_state, u16 _chip, u32 _page,
		struct scatterlist *_sg_data, struct scatterlist *_sg_oob, int _async)
{
	int ret, st;
	ktime_t t0, t1;

	if(_state->state != H2FMI_IDLE)
		return -EBUSY;

	t0 = ktime_get();
	mutex_lock(&_state->lock);
	if(_state->pending)
		h2w.finish_on_entry++;
	ret = h2fmi_finish_locked(_state);
	if(!ret && _state->async_err)
		ret = _state->async_err;
	h2acc_add(&h2w.lock, t0);
	if(ret)
	{
		mutex_unlock(&_state->lock);
		return ret;
	}

	memset(&_state->transaction, 0, sizeof(_state->transaction));
	_state->transaction.count = 1;
	_state->transaction.chips = &_chip;
	_state->transaction.pages = &_page;
	_state->transaction.sg_data = _sg_data;
	_state->transaction.sg_num_data = 1;
	_state->transaction.sg_oob = _sg_oob;
	_state->transaction.sg_num_oob = 1;

	_state->state = H2FMI_WRITE;
	t0 = ktime_get();

	h2fmi_reset(_state);
	h2fmi_set_timing_mode(_state, 1);	/* write protect off */
	h2fmi_setup_transfer(_state);		/* ECC format for writing */
	h2fmi_enable_chip(_state, _chip);
	h2fmi_set_address(_state, _page);
	ret = h2fmi_send_cmd(_state, NAND_CMD_SEQIN, 0x9);
	if(ret)
		goto out;
	writel(2, _state->base_regs + H2FMI_CREQ);
	writel(5, _state->base_regs + H2FMI_CCMD);
	ret = h2fmi_rw_large_page(_state);
	if(ret)
		goto out;
	_state->transaction.busy = 1;
	writel(NAND_CMD_PAGEPROG << 8, _state->flash_regs + H2FMI_NCMD);
	h2acc_add(&h2w.setup, t0);
	t0 = ktime_get();
	if(write_dma_irq)		/* sleep on the data channel's IRQ, then the CSTS poll is short */
		cdma_wait_peek(_state->pdata->dma0, msecs_to_jiffies(100));
	ret = h2fmi_wait(_state, _state->base_regs + H2FMI_CSTS, 2, 2);
	if(ret)
	{
		dev_err(&_state->dev->dev, "write chip %d page %u: data transfer timeout\n", _chip, _page);
		goto out;
	}
	if(cdma_wait(_state->pdata->dma0) || cdma_wait(_state->pdata->dma1))
	{
		ret = -ETIMEDOUT;
		goto out;
	}
	h2acc_add(&h2w.xfer, t0);
	t0 = ktime_get();
	writel(0, _state->base_regs + H2FMI_CREQ);
	ret = h2fmi_wait_req(_state, 2);	/* PAGEPROG */
	h2fmi_wait_req_clear(_state);
	h2acc_add(&h2w.cmd, t0);
	if(ret)
		goto out;
	if(_async)
	{
		/* the chip programs on its own now: WP stays off, CE stays selected */
		t1 = ktime_get();
		cdma_cancel(_state->pdata->dma0);
		cdma_cancel(_state->pdata->dma1);
		h2acc_add(&h2w.cancel, t1);
		h2fmi_dma_unmap(_state);
		_state->pending = 1;
		_state->pend_chip = _chip;
		_state->pend_page = _page;
		h2w.async_started++;
		_state->state = H2FMI_IDLE;
		mutex_unlock(&_state->lock);
		return 0;
	}
	t0 = ktime_get();
	if(prog_presleep_us)
		usleep_range(prog_presleep_us, prog_presleep_us + prog_presleep_us / 8 + 1);
	st = h2fmi_sync_status(_state);
	h2acc_add(&h2w.prog, t0);
	ret = h2fmi_status_result(_state, st, "write", _chip, _page);
out:
	t0 = ktime_get();
	t1 = ktime_get();
	cdma_cancel(_state->pdata->dma0);
	cdma_cancel(_state->pdata->dma1);
	h2acc_add(&h2w.cancel, t1);
	h2fmi_dma_unmap(_state);
	h2fmi_reset_timing(_state);		/* write protect back on */
	h2fmi_disable_bus(_state);
	_state->state = H2FMI_IDLE;
	mutex_unlock(&_state->lock);
	h2fmi_clear_interrupt(_state);
	h2acc_add(&h2w.tail, t0);
	return ret;
}

static int h2fmi_erase_one(struct h2fmi_state *_state, u16 _chip, u32 _row)
{
	int ret, st;
	ktime_t t0, t1;

	if(_state->state != H2FMI_IDLE)
		return -EBUSY;

	t0 = ktime_get();
	mutex_lock(&_state->lock);
	if(_state->pending)
		h2w.finish_on_entry++;
	ret = h2fmi_finish_locked(_state);
	if(!ret && _state->async_err)
		ret = _state->async_err;
	if(ret)
	{
		mutex_unlock(&_state->lock);
		return ret;
	}
	memset(&_state->transaction, 0, sizeof(_state->transaction));
	_state->state = H2FMI_ERASE;

	h2fmi_reset(_state);
	h2fmi_set_timing_mode(_state, 1);
	h2fmi_enable_chip(_state, _chip);
	h2fmi_set_block_address(_state, _row);
	ret = h2fmi_send_cmd(_state, NAND_CMD_ERASE1 | (NAND_CMD_ERASE2 << 8), 0xb);
	if(!ret)
	{
		t1 = ktime_get();
		st = h2fmi_sync_status(_state);
		h2acc_add(&h2w.erase_prog, t1);
		ret = h2fmi_status_result(_state, st, "erase", _chip, _row);
	}

	h2fmi_reset_timing(_state);
	h2fmi_disable_bus(_state);
	_state->state = H2FMI_IDLE;
	mutex_unlock(&_state->lock);
	h2fmi_clear_interrupt(_state);
	h2acc_add(&h2w.erase, t0);
	return ret;
}

static int h2fmi_write_pages(struct h2fmi_state *_state, int _count,
		u16 *_chips, u32 *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob,
		enum h2fmi_write_mode _mode)
{
	if(_state->state != H2FMI_IDLE)
		return -EBUSY;

	memset(&_state->transaction, 0, sizeof(_state->transaction));

	_state->transaction.count = _count;
	_state->transaction.chips = _chips;
	_state->transaction.pages = _pages;

	_state->transaction.sg_data = _sg_data;
	_state->transaction.sg_num_data = _sg_num_data;

	_state->transaction.sg_oob = _sg_oob;
	_state->transaction.sg_num_oob = _sg_num_oob;

	_state->transaction.write_mode = _mode;

	mutex_lock(&_state->lock);
	_state->state = H2FMI_WRITE;
	_state->write_state = H2FMI_WRITE_BEGIN;

	// TODO: data whitening?

	h2fmi_reset(_state);
	h2fmi_set_timing_mode(_state, 1);

	while(_state->write_state != H2FMI_WRITE_COMPLETE)
		h2fmi_write_state_machine(_state);

	if(_state->transaction.busy)
	{
		if(cdma_wait(_state->pdata->dma0)
				|| cdma_wait(_state->pdata->dma1))
		{
			dev_err(&_state->dev->dev, "failed to wait for DMA completion.\n");
			_state->transaction.result = -ETIMEDOUT;
		}
		else
			_state->transaction.result = 0;
	}

	cdma_cancel(_state->pdata->dma0);
	cdma_cancel(_state->pdata->dma1);
	h2fmi_dma_unmap(_state);

	h2fmi_reset_timing(_state);

	_state->state = H2FMI_IDLE;
	mutex_unlock(&_state->lock);
	h2fmi_clear_interrupt(_state);
	
	if(_state->transaction.result)
		return _state->transaction.result;

	if(_state->transaction.num_failed)
		return -EIO;

	return 0;
}

static int h2fmi_erase_blocks(struct h2fmi_state *_state,
		int _num, u16 *_ces, u32 *_pages)
{
	int i;
	int eraseOK = 1;

	if(_state->state != H2FMI_IDLE)
		return -EBUSY;

	memset(&_state->transaction, 0, sizeof(_state->transaction));

	_state->transaction.count = _num;
	_state->transaction.chips = _ces;
	_state->transaction.pages = _pages;

	mutex_lock(&_state->lock);
	_state->state = H2FMI_ERASE;

	h2fmi_reset(_state);
	h2fmi_set_timing_mode(_state, 1);

	while(_state->transaction.curr < _state->transaction.count)
	{
		int chip = _state->transaction.chips[_state->transaction.curr];
		int ret;

		if(_state->transaction.chip_mask & (1 << chip))
		{
			h2fmi_enable_chip(_state, chip);
			_state->transaction.curr++;

			ret = h2fmi_erase_prepare(_state);

			if(ret < 0)
			{
				dev_err(&_state->dev->dev, 
						"failed to erase block at %d, err %d.\n",
						_state->transaction.pages[_state->transaction.curr],
						ret);

				// TODO: store which chip failed?
				
				eraseOK = 0;
				break;
			}
			else
				_state->transaction.chip_mask &=~ (1 << chip);
		}
		else
		{
			int i;
			for(i = _state->transaction.curr;
					i < _state->transaction.count; i++)
			{
				int page;
				int chip = _state->transaction.chips[i];
				if(_state->transaction.chip_mask & (1 << chip))
					break;

				page = _state->transaction.pages[i];

				h2fmi_enable_chip(_state, chip);
				h2fmi_set_block_address(_state, page);
				h2fmi_send_cmd(_state, 
						NAND_CMD_ERASE1
						| (NAND_CMD_ERASE2 << 8), 0xb);

				_state->transaction.chip_mask |= (1 << chip);
			}
		}
	}

	// flush all of the chips used.
	for(i = 0; i < _state->transaction.count; i++)
	{
		int chip = _state->transaction.chips[i];
		int ret;

		if(!(_state->transaction.chip_mask & (1 << chip)))
			continue;

		h2fmi_enable_chip(_state, chip);

		ret = h2fmi_erase_prepare(_state);

		if(ret < 0)
		{
			dev_err(&_state->dev->dev, 
					"failed to erase block at %d, err %d.\n",
					_state->transaction.pages[_state->transaction.curr],
					ret);

			// TODO: store which chip failed?

			eraseOK = 0;
		}
		else
			_state->transaction.chip_mask &=~ (1 << chip);
	}

	h2fmi_reset_timing(_state);
	h2fmi_disable_bus(_state);

	_state->state = H2FMI_IDLE;
	mutex_unlock(&_state->lock);

	if(!eraseOK)
		return -EIO;

	return 0;
}

static int h2fmi_read_single_page(struct h2fmi_state *_state, u16 _ce, int _page,
		u8 *_buffer, int _raw)
{
	struct scatterlist sg_buf, sg_oob;
	/* >= 64: a whole Cortex-A8 cache line of its own (kmalloc-64 objects are
	 * 64-aligned; CONFIG_ARM_L1_CACHE_SHIFT is 5 here but the lines are 64) */
	u8 *oobbuf = kmalloc(max_t(size_t, _state->geo.oob_size, 64), GFP_KERNEL);
	u16 chip = _state->chip_map[_ce];
	u32 page = _page;
	int ret;

	sg_init_one(&sg_buf, _buffer, _state->geo.bytes_per_page);
	sg_init_one(&sg_oob, oobbuf, _state->geo.oob_size);

	h2fmi_setup_aes(_state, !_raw, 0);
	ret = h2fmi_read_pages(_state, 1, &chip, &page, &sg_buf, _buffer ? 1 : 0, &sg_oob, oobbuf ? 1: 0, NULL, NULL);

	kfree(oobbuf);
	return ret;
}

// NAND interface implementation

static int h2fmi_nand_default_aes(struct apple_nand *_nd, struct cdma_aes *_aes, int _dec)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	return h2fmi_default_aes(state, _aes, _dec);
}

static int h2fmi_nand_aes(struct apple_nand *_nd, struct cdma_aes *_aes)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	cdma_aes(state->pdata->dma0, _aes);
	return 0;
}

static int h2fmi_nand_read(struct apple_nand *_nd, size_t _count,
		u16 *_chips, page_t *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	return h2fmi_read_pages(state, _count, _chips, _pages,
			_sg_data, _sg_num_data, _sg_oob, _sg_num_oob, NULL, NULL);
}

static int h2fmi_nand_write(struct apple_nand *_nd, size_t _count,
		u16 *_chips, page_t *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	struct scatterlist sg_oob;
	u32 *oob;
	int j, ret;

	/* one page at a time; metadata whitened on a private, cache-line sized copy */
	if(_count != 1 || _sg_num_data != 1 || _sg_num_oob != 1)
		return -EINVAL;
	oob = kmalloc(64, GFP_KERNEL);
	if(!oob)
		return -ENOMEM;
	memset(oob, 0xff, 64);
	memcpy(oob, sg_virt(_sg_oob), min_t(size_t, _sg_oob->length, state->geo.oob_alloc_size));
	if(!state->whitening_disabled)
		for(j = 0; j < 3; j++)
			oob[j] ^= h2fmi_hash_table[(j + _pages[0]) % ARRAY_SIZE(h2fmi_hash_table)];
	sg_init_one(&sg_oob, oob, state->geo.oob_alloc_size);
	ret = h2fmi_write_one(state, _chips[0], _pages[0], _sg_data, &sg_oob, state->nand_async);
	kfree(oob);
	return ret;
}

static int h2fmi_nand_write_async(struct apple_nand *_nd, size_t _count,
		u16 *_chips, page_t *_pages,
		struct scatterlist *_sg_data, size_t _sg_num_data,
		struct scatterlist *_sg_oob, size_t _sg_num_oob)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	int ret;

	state->nand_async = 1;
	ret = h2fmi_nand_write(_nd, _count, _chips, _pages, _sg_data, _sg_num_data, _sg_oob, _sg_num_oob);
	state->nand_async = 0;
	return ret;
}

/* finish this bus's async program, if any; returns (and clears) the first failure */
static int h2fmi_nand_drain(struct apple_nand *_nd)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	int ret;

	mutex_lock(&state->lock);
	h2fmi_finish_locked(state);
	ret = state->async_err;
	state->async_err = 0;
	mutex_unlock(&state->lock);
	return ret;
}

static int h2fmi_nand_erase(struct apple_nand *_nd, size_t _count,
		u16 *_chips, page_t *_blocks)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	size_t i;
	int ret = 0;

	for(i = 0; i < _count && !ret; i++)
		ret = h2fmi_erase_one(state, _chips[i], _blocks[i]);
	return ret;
}

static int h2fmi_nand_get(struct apple_nand *_nd, int _info)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);

	switch(_info)
	{
	case NAND_NUM_CE:
		return state->geo.num_ce;
	
	case NAND_BITMAP:
		return state->bitmap;

	case NAND_BLOCKS_PER_CE:
		return state->geo.blocks_per_ce;

	case NAND_PAGES_PER_CE:
		return state->geo.pages_per_ce;

	case NAND_PAGES_PER_BLOCK:
		return state->geo.pages_per_block;
	   
	case NAND_BLOCK_ADDRESS_SPACE:
		return state->geo.block_address_space;

	case NAND_ECC_STEPS:
		return state->geo.ecc_steps;

	case NAND_ECC_BITS:
		return state->ecc_bits;

	case NAND_BYTES_PER_SPARE:
		return state->geo.bytes_per_spare;

	case NAND_BANKS_PER_CE_VFL:
		return state->geo.banks_per_ce_vfl;

	case NAND_BANKS_PER_CE:
		return state->geo.banks_per_ce;

	case NAND_BLOCKS_PER_BANK:
		return state->geo.blocks_per_bank;

	case NAND_BANK_ADDRESS_SPACE:
		return state->geo.bank_address_space;

	case NAND_TOTAL_BLOCK_SPACE:
		return state->geo.total_block_space;

	case NAND_PAGE_SIZE:
		return state->geo.bytes_per_page;

	case NAND_OOB_SIZE:
		return state->geo.oob_size;

	case NAND_OOB_ALLOC:
		return state->geo.oob_alloc_size;

	default:
		return 0;
	}
}

static int h2fmi_nand_set(struct apple_nand *_nd, int _info, int _val)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);

	switch(_info)
	{
	case NAND_BANKS_PER_CE_VFL:
		state->geo.banks_per_ce_vfl = _val;
		return 0;
	
	default:
		return -EPERM;
	}
}

static int h2fmi_nand_is_bad(struct apple_nand *_nd, u16 _ce, page_t _page)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	return h2fmi_is_block_bad(state, _ce, _page/state->geo.pages_per_block);
}

static void h2fmi_nand_set_bad(struct apple_nand *_nd, u16 _ce, page_t _page)
{
	struct h2fmi_state *state = container_of(_nd, struct h2fmi_state, nand);
	h2fmi_mark_block_bad(state, _ce, _page/state->geo.pages_per_block);
}

static int h2fmi_scan_bbt(struct h2fmi_state *_state)
{
	size_t sz = DIV_ROUND_UP(_state->geo.blocks_per_ce, 8);
	int i, ret;

	for(i = 0; i < _state->num_chips; i++)
	{
		_state->bbt[i] = kzalloc(sz, GFP_KERNEL);
		ret = apple_nand_special_page(&_state->nand, i,
				"DEVICEINFOBBT\0\0\0", _state->bbt[i], sz);
		if(ret)
			return ret;

		printk(KERN_INFO "%s: scanned one chip.\n", __func__);
	}

	printk(KERN_INFO "%s: bbt scanned!\n", __func__);
	return 0;
}

static int h2fmi_detect_nand(struct h2fmi_state *_state)
{
	char goodbuf[8];
	int ret;
	int i;
	int count = 0;
	int have_good = 0;
	struct h2fmi_timing_setup timing_setup;
	u8 timing_info[5];

	_state->num_chips = 0;
	_state->bitmap = 0;

	ret = h2fmi_reset_all(_state);
	if(ret)
		return ret;

	for(i = 0; i < H2FMI_MAX_CHIPS; i++)
	{
		char buf[8];

		h2fmi_enable_chip(_state, i);

		ret = h2fmi_readid(_state, 0);
		if(ret)
		{
			h2fmi_disable_chip(_state, i);
			return ret;
		}

		h2fmi_read(_state, buf, sizeof(buf));
		if(!memcmp(buf, "\0\0\0\0\0\0\0\0", 6) // 6 is not an error
				|| !memcmp(buf, "\xff\xff\xff\xff\xff\xff\xff\xff", 6))
		{
			h2fmi_disable_chip(_state, i);
			h2fmi_reset(_state);
			continue;
		}

		if(!have_good || memcmp(goodbuf, buf, sizeof(goodbuf)) == 0)
		{
			// We found another identical chip.
			int id = count++;

			_state->num_chips++;
			_state->bitmap |= (1 << i);
			_state->chip_map[id] = i;
			
			dev_info(&_state->dev->dev, "found chip on ce%d: %02x %02x %02x %02x %02x %02x %02x %02x.\n",
					i, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7]);

			if(!have_good)
			{
				have_good = 1;
				memcpy(goodbuf, buf, sizeof(goodbuf));
			}
		}
		else
		{
			// Weird chip.
			dev_warn(&_state->dev->dev, "weird chip on ce%d: %02x %02x %02x %02x %02x %02x %02x %02x.\n",
					i, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7]);
		}

		h2fmi_disable_chip(_state, i);
		h2fmi_reset(_state);
	}

	_state->chip_info = h2fmi_find_chip_info(goodbuf);
	if(!_state->chip_info)
	{
		dev_err(&_state->dev->dev, "failed to find device info, bailing.\n");
		return -EINVAL;
	}

	// geometry
	_state->ecc_step_shift = _state->pdata->ecc_step_shift;
	_state->geo.num_ce = count;
	_state->geo.bytes_per_page = _state->chip_info->bytes_per_page;
	_state->geo.pages_per_block = _state->chip_info->pages_per_block;
	_state->geo.block_address_space = roundup_pow_of_two(_state->geo.pages_per_block);
	_state->geo.blocks_per_ce = _state->chip_info->blocks_per_ce;
	_state->geo.pages_per_ce = _state->geo.pages_per_block * _state->geo.blocks_per_ce;
	_state->geo.ecc_steps = _state->chip_info->bytes_per_page >> _state->ecc_step_shift;
	_state->geo.bytes_per_spare = _state->chip_info->bytes_per_spare;
	_state->geo.banks_per_ce = _state->chip_info->banks_per_ce;
	_state->geo.blocks_per_bank = _state->geo.blocks_per_ce / _state->geo.banks_per_ce;
	_state->geo.oobsize = _state->geo.bytes_per_spare;
	_state->geo.oob_alloc_size = 0xC;
	_state->geo.oob_size = 0xA;

	_state->geo.chip_size = _state->geo.bytes_per_page
		* _state->geo.pages_per_block
		* _state->geo.total_block_space;
	
	_state->geo.chip_shift = ffs(_state->geo.chip_size) - 1;
	_state->geo.page_shift = ffs(_state->geo.bytes_per_page) - 1;
	_state->geo.pagemask = _state->geo.chip_shift-1;
	_state->geo.pageoffmask = _state->geo.page_shift-1;
	
	// Check for power-of-two
	if(!(_state->geo.blocks_per_ce & (_state->geo.blocks_per_ce-1)))
	{
		_state->geo.bank_address_space = _state->geo.blocks_per_ce;
		_state->geo.total_block_space = _state->geo.blocks_per_ce;
	}
	else
	{
		u32 bas = roundup_pow_of_two(_state->geo.blocks_per_ce);
		_state->geo.bank_address_space = bas;
		_state->geo.total_block_space = ((_state->geo.banks_per_ce-1)*bas)
			+ _state->geo.blocks_per_bank;
	}
	
	_state->ecc_bits = h2fmi_calculate_ecc_bits(_state);

	if(_state->ecc_bits > 8)
	{
		_state->ecc_tag = (_state->ecc_bits*8)/10;
	}
	else
		_state->ecc_tag = 8;

	_state->ecc_fmt = ((_state->ecc_bits & 0x1F) << 3) | 5;
	_state->page_fmt = _state->geo.ecc_steps | 0x40000
		| (_state->geo.oob_size << 25)
		| (_state->geo.oob_size << 19);

	dev_info(&_state->dev->dev, "ecc-fmt=0x%08x, page-fmt=0x%08x.\n",
			_state->ecc_fmt, _state->page_fmt);

	// timing
	memset(&timing_setup, 0, sizeof(timing_setup));
	
	timing_setup.freq = t4_lperf1_hz();
	dev_info(&_state->dev->dev, "lperf1 %llu Hz\n", (unsigned long long)timing_setup.freq);

	timing_setup.f = _state->pdata->smth->some_array[3];
	timing_setup.g = _state->pdata->smth->some_array[4];
	timing_setup.h = _state->pdata->smth->some_array[5];
	timing_setup.i = _state->pdata->smth->some_array[6];
	timing_setup.j = _state->chip_info->timing.unk4;
	timing_setup.k = _state->chip_info->timing.unk5;
	timing_setup.l = _state->chip_info->timing.unk6;
	timing_setup.m = _state->chip_info->timing.unk7;
	timing_setup.n = _state->chip_info->timing.unk8;

	timing_setup.o = 0;

	timing_setup.p = _state->chip_info->timing.unk1;
	timing_setup.q = _state->chip_info->timing.unk2;
	timing_setup.r = _state->chip_info->timing.unk3;

	ret = h2fmi_setup_timing(&timing_setup, timing_info);
	if(ret)
		return ret;

	_state->timing = (timing_info[4] & 0xF)
					| ((timing_info[3] & 0xF) << 4)
					| ((timing_info[1] & 0xF) << 8)
					| ((timing_info[0] & 0xF) << 12)
					| ((timing_info[2] & 0xF) << 16);
	writel(_state->timing, _state->flash_regs + H2FMI_TIMING);
	dev_info(&_state->dev->dev, "timing 0x%08x.\n", _state->timing);

	printk("h2fmi: scanning bbt...\n");

	ret = h2fmi_scan_bbt(_state);
	if(ret)
		return ret;

	return apple_nand_register(&_state->nand,
							   _state->pdata->vfl,
							   &_state->dev->dev);
}

/* t4nand: bus instance created by t4nand.c (regs already mapped, gates on) */
int t4_h2fmi_init(struct platform_device *_dev, int bus, struct h2fmi_platform_data *pdata,
		  void __iomem *base, void __iomem *flash, void __iomem *ecc,
		  phys_addr_t base_pa, int gate, int gate_bch)
{
	struct h2fmi_state *state;
	static int hashed;

	if (!hashed) {
		int i;
		uint32_t val = 0x50F4546A;

		for (i = 0; i < ARRAY_SIZE(h2fmi_hash_table); i++) {
			int j;

			val = (0x19660D * val) + 0x3C6EF35F;
			for (j = 1; j < 763; j++)
				val = (0x19660D * val) + 0x3C6EF35F;
			h2fmi_hash_table[i] = val;
		}
		hashed = 1;
	}
	state = devm_kzalloc(&_dev->dev, sizeof(*state), GFP_KERNEL);
	if (!state)
		return -ENOMEM;
	state->dev = _dev;
	state->pdata = pdata;
	mutex_init(&state->lock);
	state->nand.default_aes = h2fmi_nand_default_aes;
	state->nand.aes = h2fmi_nand_aes;
	state->nand.read = h2fmi_nand_read;
	state->nand.write = h2fmi_nand_write;
	state->nand.write_async = h2fmi_nand_write_async;
	state->nand.drain = h2fmi_nand_drain;
	state->nand.erase = h2fmi_nand_erase;
	state->nand.get = h2fmi_nand_get;
	state->nand.set = h2fmi_nand_set;
	state->nand.is_bad = h2fmi_nand_is_bad;
	state->nand.set_bad = h2fmi_nand_set_bad;
	state->base_regs = base;
	state->flash_regs = flash;
	state->ecc_regs = ecc;
	state->base_dma = base_pa;
	state->gate = gate;
	state->gate_bch = gate_bch;
	h2fmi_init(state);
	h2fmi_calibrate_sleep();
	return h2fmi_detect_nand(state);
}
